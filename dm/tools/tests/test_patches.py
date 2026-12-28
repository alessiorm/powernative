"""The rewriter's per-build patch files (dm/tools/sdk_patches.py, dm/games/<id>/patches.py, loaded by dm/tools/patch_nso.py): no build ID is claimed twice, every entry has
the form patch_nso.py expects, a game's file names only builds of its own profile's non-sdk modules, sdk_patches.py only sdk modules some profile ships; and the NSP script's
rewrite step keys its reuse on the patch files of the game's builds only. No game files needed (temporary files only in a temporary folder)."""
import ast
import glob
import importlib.util
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
from typing import Any
import runpy
import unittest
from unittest import mock

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools')); sys.path.insert(0, str(REPO / 'dm/games'))
import game   # noqa: E402
import docs_patches   # noqa: E402

FILES = [REPO / 'dm/tools/sdk_patches.py'] + sorted((REPO / 'dm/games').glob('*/patches.py'))


def load(path, n):
    spec = importlib.util.spec_from_file_location(f'patches_{n}', path); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    return m


MODS = {p: load(p, n) for n, p in enumerate(FILES)}
HEX = re.compile(r'[0-9a-f]+$')

# Execute the driver's actual file discovery and registry without loading a game image.
source = REPO / 'dm/tools/patch_nso.py'; tree = ast.parse(source.read_text())
start = next(i for i, n in enumerate(tree.body) if isinstance(n, ast.Assign) and ast.unparse(n.targets[0]) == 'SHARED')   # the shared files, then PATCH_FILES
end = next(i for i, n in enumerate(tree.body[start:], start) if isinstance(n, ast.Assign) and ast.unparse(n.targets[0]) == 'BUILD_ID')
REGISTRY_CODE = compile(ast.Module(body=tree.body[start:end], type_ignores=[]), str(source), 'exec')


def builds_of(g):   # {build ID: module name} of a profile's build rows and nro_build rows (a profile or its title ID)
    g = game.load(g) if isinstance(g, str) else g
    out = {bid: m for row in g.builds().values() for m, bid in row.items() if m != 'display'}
    out.update({bid: m for _, *mods in g.values('nro_build') for m, bid in (x.split('=', 1) for x in mods)})
    return out


class Registry(unittest.TestCase):
    def test_stub_data_address_accepts_interleaved_low_instruction(self):
        import struct
        from nso_asm import ADRP, LDRX
        fn = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == 'stub_address')
        code = compile(ast.Module(body=[fn], type_ignores=[]), str(source), 'exec')
        words = [ADRP(8, 0, 0x123450), ADRP(9, 4, 0x456700), LDRX(8, 8, 0x450 // 8)]
        env = {'struct': struct, 'ORIG_TEXT': struct.pack('<3I', *words)}
        exec(code, env)
        self.assertEqual(env['stub_address'](0, 'test', 8), 0x123450)
        with self.assertRaisesRegex(AssertionError, 'adrp register'): env['stub_address'](4, 'test', 8)
        with self.assertRaisesRegex(AssertionError, 'invalid address'): env['stub_address'](0, 'test', 0)

    def test_no_build_claimed_twice(self):
        for kind in ('CUTS', 'OBS', 'FRAME_STEP', 'STUBS', 'CAPABILITIES'):
            seen = {}
            for p, m in MODS.items():
                for bid in getattr(m, kind, {}):
                    self.assertNotIn(bid, seen, f'{kind} of {bid} in {seen.get(bid)} and {p}'); seen[bid] = p

    def test_frame_skip_rows_opt_in(self):   # OBS_MTF_SKIP rows (a game's own draw flag) only in a profile with fps_decouple skip, which patch_nso.py also refuses; the number is dm.h's
        dmh = (REPO / 'dm/host/dm.h').read_text()
        self.assertRegex(dmh, r'\bOBS_MTF_SKIP = 39\b')
        self.assertIn("OBS_MTF_SKIP = 39", source.read_text())
        for p, m in MODS.items():
            rows = [oid for gates in getattr(m, 'OBS', {}).values() for _, oid, _, _ in gates if oid & 0xff == 39]
            if rows:
                self.assertIn(['skip'], game.load(p.parent.name).values('fps_decouple'), p)
                self.assertEqual(sorted(oid >> 8 for oid in rows), [0, 1], p)   # the frame's start and the submit (mtf_speed.c GATE_FRAME, GATE_SUBMIT)

    def test_entry_forms(self):
        tables = {
            'CUTS', 'OBS', 'FRAME_STEP', 'STUBS', 'CAPABILITIES', 'MATCH_CUTS',
            'MATCH_FRAME_STEP', 'MATCH_STUBS', 'BINDING', 'VARIANT_CUTS', 'NATIVE_UE_MALLOC',
        }
        allowed = tables | set(dir(__import__('nso_asm')))
        for p, m in MODS.items():
            for bid, cuts in getattr(m, 'CUTS', {}).items():
                self.assertRegex(bid, r'^[0-9a-f]{32}$')
                for off, ob, nb, why in cuts:
                    self.assertTrue(isinstance(off, int) and HEX.match(ob) and HEX.match(nb) and len(ob) == len(nb) and len(ob) % 8 == 0 and why, f'{p} {bid} {off:#x}')
            for bid, gates in getattr(m, 'OBS', {}).items():
                for off, oid, word, why in gates:
                    self.assertTrue(isinstance(off, int) and isinstance(oid, int) and HEX.match(word) and len(word) == 8 and why, f'{p} {bid} {off:#x}')
            for kind in ('FRAME_STEP', 'STUBS'):
                for bid, fn in getattr(m, kind, {}).items():
                    self.assertTrue(callable(fn), f'{p} {kind} {bid}')
            for bid, names in getattr(m, 'CAPABILITIES', {}).items():
                self.assertRegex(bid, r'^[0-9a-f]{32}$')
                self.assertEqual(len(names), len(set(names)))
                for name in names: self.assertRegex(name, r'^[A-Z][A-Z0-9_]*$')
            unknown = {k for k in vars(m) if k.isupper() and not k.startswith('_')} - allowed
            self.assertFalse(unknown, f'{p}: a table patch_nso.py does not read')
            # every patch file states each patch's binding (docs_patches.py "Binding"), and no goal is tighter than the binding now
            self.assertTrue(getattr(m, 'BINDING', None), f'{p}: no BINDING (docs/agents/game-patches.md, "Binding")')
            for e in m.BINDING: self.assertIsNone(docs_patches.binding_error(e, own=p.name == 'patches.py'), f'{p}')

    def test_unreviewed_goals_stay_in_a_games_own_build_bound_patches(self):
        e = {'what': 'a cut', 'now': 'build', 'goal': 'unreviewed', 'purpose': 'memory', 'why': 'found at bring-up'}
        self.assertIsNone(docs_patches.binding_error(e, own=True))
        self.assertIsNotNone(docs_patches.binding_error(e))   # sdk_patches.py, host rows, translator rules and switches review theirs
        self.assertIsNotNone(docs_patches.binding_error(dict(e, now='game'), own=True))
        self.assertIsNotNone(docs_patches.binding_error(dict(e, blocked='why'), own=True))
        self.assertEqual(docs_patches.status(e), 'unreviewed')
        reviewed = (dict(e, goal='sdk'), [], {'a', 'b'})
        self.assertLess(docs_patches.payoff(reviewed), docs_patches.payoff((e, [], {'a', 'b', 'c'})))   # after every reviewed gap

    def test_function_match_rules(self):
        from nso_match import validate
        for p, m in MODS.items():
            for module, rules in getattr(m, 'MATCH_CUTS', {}).items():
                if p.name == 'sdk_patches.py':   # SDK-wide: Nintendo's sdk module of any game
                    self.assertEqual(module, 'sdk')
                else:
                    self.assertEqual(p.name, 'patches.py')
                    self.assertIn(module, game.load(p.parent.name).words('modules'))
                    self.assertNotEqual(module, 'sdk', 'SDK fixes belong in sdk_patches.py, for every game')
                self.assertTrue(rules)
                for rule in rules: validate(rule)

    def test_engine_rules(self):
        # engine-wide rules (engine_patches.py): function-matched cuts of a game's own modules, never of Nintendo's sdk, whatever the profile
        from nso_match import validate
        m = runpy.run_path(str(REPO / 'dm/tools/engine_patches.py'))
        self.assertTrue(m['MATCH_CUTS'])
        self.assertFalse({k for k in m if k.isupper()} - {'MATCH_CUTS'}, 'engine_patches.py holds only MATCH_CUTS: no build-keyed tables')
        for module, rules in m['MATCH_CUTS'].items():
            self.assertNotEqual(module, 'sdk', "Nintendo's SDK fixes belong in sdk_patches.py")
            for rule in rules: validate(rule)

    def test_function_matched_frame_steps(self):
        # one frame step per main, in a game's own patches.py; its stub writes only inside the function it was matched by and the other functions it names (docs_patches.frame_step_sites
        # with that base), and writes no site in another function it could not find (ctx.others[label] None)
        from nso_match import validate_stub
        for p, m in MODS.items():
            for kind, module, rules in ((table_kind, mod_name, entries) for table_kind in ('MATCH_FRAME_STEP', 'MATCH_STUBS') for mod_name, entries in getattr(m, table_kind, {}).items()):
                self.assertEqual((p.name, module), ('patches.py', 'main'), f'{p}')
                self.assertTrue(rules); self.assertEqual(len({r['name'] for r in rules}), 1, f'{p}: a main has one frame step')
                for rule in rules:
                    if 'fps_required' in rule:
                        self.assertEqual(kind, 'MATCH_STUBS'); self.assertIsInstance(rule['fps_required'], bool)
                    validate_stub({k: v for k, v in rule.items() if k != 'fps_required'})
                    if 'calls' in rule or 'locate' in rule:   # anchored: with each reviewed result of its find, the stub writes inside its anchor function and any companion functions
                        for found in rule['reviewed']:
                            sites, _, in_others, _ = docs_patches.frame_step_sites(rule['stub'], base=0x100000, others=rule.get('others', ()), found=found)
                            self.assertTrue(sites or any(in_others.values()), f'{p}: {rule["name"]} writes no site')
                            # The measured actor clocks and fades were located and verified with the frame-step reader.
                            external = found.get('variable', ()) if isinstance(found, dict) else ()
                            external = set(external[:4] + external[5:]) if external else set()
                            if isinstance(found, dict): external.update(off for off, _, _ in found.get("fade copies", ()))
                            self.assertTrue(all(0x100000 <= off < 0x200000 or off - 0x100000 in external
                                                for off, _ in sites), f'{p}: {rule["name"]} has an unrecognized external site')
                            moved, _, moved_others, _ = docs_patches.frame_step_sites(
                                rule['stub'], base=0x101000, others=rule.get('others', ()), found=found)
                            self.assertEqual(moved, [(off + 0x1000, why) for off, why in sites])
                            self.assertEqual(moved_others, in_others)
                            for label, got in in_others.items():
                                self.assertTrue(all(0 <= off < docs_patches.OTHER_STEP for off, _ in got), f'{p}: {label} writes outside its function')
                        continue
                    sites, _, in_others, _ = docs_patches.frame_step_sites(rule['stub'], base=0x100000, others=rule.get('others', {}))
                    self.assertTrue(sites, f'{p}: {rule["name"]} writes no site')
                    for off, why in sites: self.assertTrue(0x100000 <= off < 0x100000 + rule['size'], f'{p}: {rule["name"]} site {off:#x} outside its function')
                    for label, got in in_others.items():   # a function named only as a precondition (its fields read) has no site
                        for off, why in got: self.assertTrue(0 <= off < rule['others'][label]['size'], f'{p}: {label} site {off:#x} outside its function')
                    if rule.get('others'):   # none found: the stub leaves those parts out
                        rest = []
                        ctx = docs_patches.types.SimpleNamespace(here=lambda: 0x8000000, emit=lambda w: None, site=lambda off, orig: None, put=lambda off, words, why, rest=rest: rest.append(off),
                                                                 state=0x9000000, render_scale=0, step_max=0, base=0x100000, others={label: None for label in rule['others']}, capabilities=set(), fps_ready=False)
                        rule['stub'](ctx)
                        self.assertTrue(all(0x100000 <= off < 0x100000 + rule['size'] for off in rest), f'{p}: {rule["name"]} writes outside its function without its others')
                        if rule.get('fps_required'): self.assertFalse(ctx.fps_ready, f'{p}: incomplete correction enables a native frame target')

    # (upstream nxnative's tests of its Mario Kart World frame-step stub and Ocarina of Time movie cuts are not here: this tree keeps its own profiles of those two games,
    # whose patches.py drive the same functions through the Android host's fps_steps and the build's own frame step; docs/local/play-local.md group 11)

    def _make_fde_image(self, fns):
        import struct
        out = bytearray(0x4000)
        struct.pack_into('<I', out, 4, 0x20)
        out[0x20:0x24] = b'MOD0'
        struct.pack_into('<ii', out, 0x30, 0x3000 - 0x20, 0x300c + len(fns) * 8 - 0x20)
        out[0x3000:0x3004] = bytes((1, 0x1b, 3, 0x3b))
        struct.pack_into('<iI', out, 0x3004, 0x3200 - 0x3004, len(fns))
        struct.pack_into('<II', out, 0x3200, 16, 0)
        out[0x3208:0x3211] = b'\x01zR\0\x04\x78\x1e\x01\x1b'
        for i, (s, ws) in enumerate(sorted(fns.items())):
            struct.pack_into('<' + 'I' * len(ws), out, s, *ws)
            fde = 0x3240 + i * 24
            struct.pack_into('<ii', out, 0x300c + i * 8, s - 0x3000, fde - 0x3000)
            struct.pack_into('<IIiI', out, fde, 16, fde + 4 - 0x3200, s - (fde + 8), len(ws) * 4)
        return out

    def test_sdk_wide_rules_change_what_their_names_say(self):
        # Every SDK-wide rule locates its target structurally (or by reviewed loop bytes for placement), preserving destination registers.
        # Verify positive matches, non-overlap between old_vamm and align, and fail-closed rejection on broken invariants.
        import nso_asm, nso_match
        m = MODS[REPO / 'dm/tools/sdk_patches.py']
        rules = {r['name']: r for r in m.MATCH_CUTS['sdk']}
        for rule in m.MATCH_CUTS['sdk']:
            with self.subTest(rule=rule['name']):
                self.assertTrue(callable(rule.get('locate')))

        NOP = 0xd503201f

        make_sdk_image = self._make_fde_image

        def make_node_fn(start, *, rd0=8, rd1=9, orr=False, stp_limit=False, with_stp12=True, with_limit_store=True):
            ws = [NOP] * 50
            c0 = (0x320b23e0 if orr else 0x52a7fc00) | rd0
            c1 = (0x320b23e0 if orr else 0x52a7fc00) | rd1
            ws[4] = c0
            ws[6] = 0x8b000020 | (rd0 << 16) | rd0   # add x<rd0>, x1, x<rd0>
            if with_stp12:
                ws[8] = 0xa9000801                    # stp x1, x2, [x0]
            if with_limit_store:
                ws[10] = (0xa9028000 | rd0) if stp_limit else (0xf9001400 | rd0)
            ws[12] = nso_asm.BL(start + 48, 0x100)
            ws[30] = c1
            ws[32] = 0xa9020000 | (rd1 << 10)         # stp x0, x<rd1>, [x0, #0x20]
            ws[49] = 0xd65f03c0
            return ws

        def make_old_vamm_node_fn(
            start,
            *,
            rd0=9,
            rd1=10,
            orr=True,
            direct_limit_store=False,
            pad=0,
            with_stp_base_size=True,
            with_limit_store=True,
            with_unit_heap=True,
            with_occ_store=True,
            with_sentinel=True,
            alloc_helper=0x100,
        ):
            ws = [NOP] * (56 + pad)
            p = pad
            c0 = (0x320203e0 if orr else 0x52a80000) | rd0
            c1 = (0x320203e0 if orr else 0x52a80000) | rd1
            ws[p + 1] = 0xaa0003f4                                # mov x20, x0
            ws[p + 2] = 0xaa0103e8                                # mov x8, x1
            ws[p + 3] = 0x321403e1 if orr else 0x52820001         # mov w1, #0x1000
            ws[p + 4] = 0xaa1403f5                                # mov x21, x20
            ws[p + 5] = c0
            if with_stp_base_size:
                ws[p + 6] = 0xa9000a88                            # stp x8, x2, [x20]
            ws[p + 7] = 0x8b000100 | (rd0 << 16) | rd0            # add x<rd0>, x8, x<rd0>
            if with_limit_store:
                if direct_limit_store:
                    ws[p + 9] = 0xf9001680 | rd0                  # str x<rd0>, [x20, #0x28]
                else:
                    ws[p + 8] = 0xf8018ea8                        # str x8, [x21, #0x18]!
                    ws[p + 9] = 0xf9000aa0 | rd0                  # str x<rd0>, [x21, #0x10]
            ws[p + 11] = nso_asm.BL(start + (p + 11) * 4, 0x140)  # bl AllocateMemoryPages
            if with_unit_heap:
                ws[p + 16] = 0x321403e1 if orr else 0x52820001    # mov w1, #0x1000
                ws[p + 17] = 0x321c07e2 if orr else 0x52800602    # mov w2, #0x30
            ws[p + 20] = nso_asm.BL(start + (p + 20) * 4, 0x180)  # bl UnitHeap::Initialize
            ws[p + 24] = nso_asm.BL(start + (p + 24) * 4, alloc_helper)  # bl alloc_node
            ws[p + 28] = c1
            if with_occ_store:
                ws[p + 30] = 0xa9020109 | (rd1 << 10)             # stp x9, x<rd1>, [x8, #0x20]
            if with_sentinel:
                ws[p + 36] = 0xa9027d09                           # stp x9, xzr, [x8, #0x20]
            ws[p + 55] = 0xd65f03c0
            return ws, (p + 5) * 4, (p + 28) * 4

        def make_align_fn(start=0x400, *, r32m=11, r1g=10, r4m=8, mid=10, out=10, sz_hi=20, sz_mid=20, orr=False, with_csel=True, with_guard=True, alloc_helper=0x100):
            ws = [NOP] * 60
            ws[4] = nso_asm.BL(start + 16, alloc_helper)
            ws[10] = 0xd35efc00 | (sz_hi << 5) | 10   # lsr x10, x<sz_hi>, #0x1e
            ws[11] = 0xd359fc00 | (sz_mid << 5) | 9   # lsr x9, x<sz_mid>, #0x19
            ws[12] = (0x320703e0 if orr else 0x52a04000) | r32m
            ws[14] = (0x320203e0 if orr else 0x52a80000) | r1g
            ws[16] = (0x320a03e0 if orr else 0x52a00800) | r4m
            if with_csel:
                ws[17] = 0x9a800000 | (r1g << 16) | (r32m << 5) | mid
                ws[19] = 0x9a800000 | (mid << 16) | (r4m << 5) | out
            if with_guard:
                ws[24] = 0xb2402c00 | (out << 5) | 9   # orr x9, x<out>, #0xfff
                ws[25] = 0xcb0003e0 | (out << 16) | out
            ws[59] = 0xd65f03c0
            return ws

        vamm_rule, node_rule, align_rule = rules[m.old_vamm], rules[m.node_area], rules[m.alignment]
        # The old allocator also matches the structural size-class test. Only
        # a complete old constructor + allocator pair owns its 1 GB instruction.
        old_ctor, c0_off, c1_off = make_old_vamm_node_fn(0x200)
        img_old = make_sdk_image({
            0x100: [0xd65f03c0], 0x140: [0xd65f03c0], 0x180: [0xd65f03c0],
            0x200: old_ctor, 0x400: make_align_fn(0x400, orr=True),
        })
        def resolve_sdk(data):
            return nso_match.resolve(data, 0x2000, m.MATCH_CUTS['sdk'], lambda _: None, red=False)
        self.assertEqual(
            [(c[0], c[2]) for c in resolve_sdk(img_old)],
            [(0x200 + c0_off, '0980a052'), (0x200 + c1_off, '0a80a052'), (0x438, '0a40a052')],
        )
        # SDK 5 copies x0 and x1 like the older constructor but reserves 0x3fe00000.
        # It gets the 62 MiB node area and all three 2 MiB alignment cuts together.
        saved, limit, occupied = make_old_vamm_node_fn(0x200, direct_limit_store=True)
        saved[limit // 4], saved[occupied // 4] = 0x320b23e9, 0x320b23ea
        self.assertEqual(
            [(c[0], c[2]) for c in resolve_sdk(make_sdk_image({
                0x100: [0xd65f03c0], 0x140: [0xd65f03c0], 0x180: [0xd65f03c0],
                0x200: saved, 0x400: make_align_fn(0x400, orr=True),
            }))],
            [(0x200 + limit, '097ca052'), (0x200 + occupied, '0a7ca052'),
             (0x430, '0b04a052'), (0x438, '0a04a052'), (0x440, '0804a052')],
        )
        # Without the 0x40000000 constructor, align() owns all three size classes.
        self.assertEqual(
            [c[2] for c in resolve_sdk(make_sdk_image({0x100: [0xd65f03c0], 0x400: make_align_fn(0x400, orr=True)}))],
            ['0b04a052', '0a04a052', '0804a052'],
        )
        # Reallocated registers, shifted prologue, movz encoding, and direct [x20, #0x28] limit store.
        old_ctor2, c0_off2, c1_off2 = make_old_vamm_node_fn(0x200, rd0=12, rd1=13, orr=False, direct_limit_store=True, pad=4)
        img_old2 = make_sdk_image({
            0x100: [0xd65f03c0], 0x140: [0xd65f03c0], 0x180: [0xd65f03c0],
            0x200: old_ctor2, 0x400: make_align_fn(0x400, r32m=15, r1g=14, r4m=13, mid=12, out=11, orr=False),
        })
        self.assertEqual(
            [(c[0], c[2]) for c in resolve_sdk(img_old2)],
            [(0x200 + c0_off2, '0c80a052'), (0x200 + c1_off2, '0d80a052'), (0x438, '0e40a052')],
        )

        for label, fns, exp_offs, exp_news in [
            ('node_mov_reallocated_regs', {0x100: [0xd65f03c0], 0x400: make_node_fn(0x400, rd0=12, rd1=14)},
             [0x400 + 16, 0x400 + 120], ['0c7ca052', '0e7ca052']),
            ('node_orr_stp_limit', {0x100: [0xd65f03c0], 0x400: make_node_fn(0x400, orr=True, stp_limit=True)},
             [0x400 + 16, 0x400 + 120], ['087ca052', '097ca052']),
        ]:
            with self.subTest(pos=label):
                cuts = nso_match.resolve(make_sdk_image(fns), 0x2000, [node_rule], lambda _: None, red=False)
                self.assertEqual([c[0] for c in cuts], exp_offs)
                self.assertEqual([c[2] for c in cuts], exp_news)

        for label, fns, exp_news in [
            ('align_mov_reallocated', {0x100: [0xd65f03c0], 0x400: make_align_fn(0x400, r32m=15, r1g=14, r4m=13, mid=12, out=11)},
             ['0f04a052', '0e04a052', '0d04a052']),
            ('align_orr', {0x100: [0xd65f03c0], 0x400: make_align_fn(0x400, orr=True)},
             ['0b04a052', '0a04a052', '0804a052']),
        ]:
            with self.subTest(pos=label):
                cuts = nso_match.resolve(make_sdk_image(fns), 0x2000, [align_rule], lambda _: None, red=False)
                self.assertEqual([c[2] for c in cuts], exp_news)

        helpers = {0x100: [0xd65f03c0], 0x140: [0xd65f03c0], 0x180: [0xd65f03c0], 0x1c0: [0xd65f03c0]}
        for label, rule, fns in [
            ('old_vamm_missing_stp_base_size', vamm_rule, {**helpers, 0x200: make_old_vamm_node_fn(0x200, with_stp_base_size=False)[0], 0x400: make_align_fn(0x400, orr=True)}),
            ('old_vamm_missing_limit_store', vamm_rule, {**helpers, 0x200: make_old_vamm_node_fn(0x200, with_limit_store=False)[0], 0x400: make_align_fn(0x400, orr=True)}),
            ('old_vamm_missing_unit_heap', vamm_rule, {**helpers, 0x200: make_old_vamm_node_fn(0x200, with_unit_heap=False)[0], 0x400: make_align_fn(0x400, orr=True)}),
            ('old_vamm_missing_occ_store', vamm_rule, {**helpers, 0x200: make_old_vamm_node_fn(0x200, with_occ_store=False)[0], 0x400: make_align_fn(0x400, orr=True)}),
            ('old_vamm_missing_sentinel', vamm_rule, {**helpers, 0x200: make_old_vamm_node_fn(0x200, with_sentinel=False)[0], 0x400: make_align_fn(0x400, orr=True)}),
            ('old_vamm_no_shared_callee', vamm_rule, {**helpers, 0x200: make_old_vamm_node_fn(0x200, alloc_helper=0x100)[0], 0x400: make_align_fn(0x400, orr=True, alloc_helper=0x1c0)}),
            ('old_vamm_no_align', vamm_rule, {**helpers, 0x200: make_old_vamm_node_fn(0x200)[0]}),
            ('old_vamm_ambiguous', vamm_rule, {**helpers, 0x200: make_old_vamm_node_fn(0x200)[0], 0x600: make_old_vamm_node_fn(0x600)[0], 0x400: make_align_fn(0x400, orr=True)}),
            ('node_mixed_ambiguous', node_rule, {**helpers, 0x200: saved, 0x400: make_node_fn(0x400)}),
            ('node_missing_stp12', node_rule, {0x100: [0xd65f03c0], 0x400: make_node_fn(0x400, with_stp12=False)}),
            ('node_missing_limit_store', node_rule, {0x100: [0xd65f03c0], 0x400: make_node_fn(0x400, with_limit_store=False)}),
            ('node_ambiguous', node_rule, {0x100: [0xd65f03c0], 0x400: make_node_fn(0x400), 0x600: make_node_fn(0x600)}),
            ('align_mismatched_sz_reg', align_rule, {0x100: [0xd65f03c0], 0x400: make_align_fn(0x400, sz_hi=20, sz_mid=19)}),
            ('align_no_csel', align_rule, {0x100: [0xd65f03c0], 0x400: make_align_fn(0x400, with_csel=False)}),
            ('align_no_guard', align_rule, {0x100: [0xd65f03c0], 0x400: make_align_fn(0x400, with_guard=False)}),
            ('align_ambiguous', align_rule, {0x100: [0xd65f03c0], 0x400: make_align_fn(0x400), 0x600: make_align_fn(0x600)}),
        ]:
            with self.subTest(neg=label):
                self.assertEqual(nso_match.resolve(make_sdk_image(fns), 0x2000, [rule], lambda _: None, red=False), [])

    def test_region_placement_takes_the_lowest_hole(self):
        # The placement rule's loop, run before and after its cuts by a small interpreter of the instructions it uses, over trees of regions laid out as the SDK's (node +0x0 left,
        # +0x8 right, +0x10 parent, +0x20 start, +0x28 size; a fixed region at the bottom and an empty one at the end). Before: the highest hole that fits, 4 KB clear on both sides.
        # After: the lowest hole that fits, regions may touch. Both fail with no hole, the cut search included at the empty top region (its successor climbs to the root, parent 0).
        import random, struct
        from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
        from capstone.arm64 import ARM64_OP_REG, ARM64_OP_MEM
        import nso_match
        m = MODS[REPO / 'dm/tools/sdk_patches.py']
        loop = m._place_loop
        cut = bytearray(loop)
        for off, old, new, _ in m._place_cuts:
            self.assertEqual(loop[off:off + 4].hex(), old); cut[off:off + 4] = bytes.fromhex(new)
        CODE, M64 = 0x10000, (1 << 64) - 1
        md = Cs(CS_ARCH_ARM64, CS_MODE_ARM); md.detail = True
        def decode(code):   # address → (mnemonic, condition, operands: ('r', name) / ('i', value) / ('m', base name, displacement))
            prog = {}
            for i in md.disasm(bytes(code), CODE):
                ops = []
                for o in i.operands:
                    if o.type == ARM64_OP_REG: ops.append(('r', str(i.reg_name(o.reg))))
                    elif o.type == ARM64_OP_MEM: ops.append(('m', str(i.reg_name(o.mem.base)), o.mem.disp))
                    else: ops.append(('i', (o.imm & M64) << o.shift.value & M64))
                prog[i.address] = (i.mnemonic, i.cc, ops, i.op_str)
            self.assertEqual(len(prog) * 4, len(code))
            return prog
        def run(code, mem, header, align, size):
            prog = decode(code)
            x = {'x0': header, 'x9': 0, 'x10': align, 'x20': size, 'xzr': 0}
            nzcv = [0, 0, 0, 0]
            def sub_flags(a, b):
                r = (a - b) & M64
                nzcv[:] = [r >> 63, int(r == 0), int(a >= b), ((a ^ b) & (a ^ r)) >> 63 & 1]
            def cond(cc):   # capstone 5: EQ 1, NE 2, HS 3, LO 4, HI 9
                n, z, c, v = nzcv
                return {1: z, 2: not z, 3: c, 4: not c, 9: c and not z}[cc]
            def val(o): return x[o[1]] if o[0] == 'r' else o[1]
            def addr(o): return x[o[1]] + o[2]
            pc = CODE
            for _ in range(100000):
                if pc == CODE + len(code): return None                     # the cbz at +0x70 or fallthrough at +0xa0: no parent left, no hole
                if pc == CODE + len(code) + 0x14: return x['x13']        # the b at +0x68: the region starts at x13
                mn, cc, ops, text = prog[pc]; nxt = pc + 4
                rd = ops[0][1] if ops and ops[0][0] == 'r' else ''
                if mn == 'nop': pass
                elif mn == 'mov': x[rd] = val(ops[1])
                elif mn in ('add', 'sub', 'and', 'orr'):
                    a, b = val(ops[1]), val(ops[2])
                    x[rd] = {'add': a + b, 'sub': a - b, 'and': a & b, 'orr': a | b}[mn] & M64
                elif mn == 'neg': x[rd] = -val(ops[1]) & M64
                elif mn == 'cmp': sub_flags(x[rd], val(ops[1]))
                elif mn == 'ccmp':
                    if cond(cc): sub_flags(x[rd], val(ops[1]))
                    else: nzcv[:] = [ops[2][1] >> k & 1 for k in (3, 2, 1, 0)]
                elif mn == 'ldr': x[rd] = mem.get(addr(ops[1]), 0)
                elif mn == 'ldp': a = addr(ops[2]); x[rd], x[ops[1][1]] = mem.get(a, 0), mem.get(a + 8, 0)
                elif mn in ('cbz', 'cbnz'):
                    if (x[rd] == 0) == (mn == 'cbz'): nxt = ops[1][1]
                elif mn == 'b': nxt = ops[0][1]
                elif mn.startswith('b.'):
                    if cond(cc): nxt = ops[0][1]
                else: self.fail(f'{mn} {text}')
                x['xzr'] = 0; pc = nxt
            self.fail('the search did not end')
        def tree(regions, shape='balanced'):   # a tree of (start, size), in order; returns (memory, header address)
            mem, header = {}, 0x1000
            def build(lo, hi, parent):
                if lo >= hi: return 0
                mid = lo if shape == 'right' else hi - 1 if shape == 'left' else (lo + hi) // 2
                node = 0x100000 + mid * 0x40
                mem[node + 0x10], mem[node + 0x20], mem[node + 0x28] = parent, *regions[mid]
                mem[node], mem[node + 8] = build(lo, mid, node), build(mid + 1, hi, node)
                return node
            mem[header] = build(0, len(regions), 0)
            return mem, header
        def expect(regions, align, size, lowest):
            holes = [(a + n, b) for (a, n), (b, _) in zip(regions, regions[1:])]
            if lowest:
                fits = [s for lo, hi in holes for s in [(lo + align - 1) // align * align] if s + size <= hi]
                return fits[0] if fits else None
            fits = [s for lo, hi in reversed(holes) for s in [(lo + 0x1000 + align - 1) // align * align] if s + size + 0x1000 <= hi]
            return fits[0] if fits else None
        MB, base, end = 1 << 20, 0x8000000, 0x8000000 + (5 << 30)
        rng = random.Random(4079)
        for trial in range(300):
            regions, at = [(base, 62 * MB)], base + 62 * MB
            while at < end - 64 * MB:
                at += rng.choice((0, 0, 0x1000, 2 * MB, 64 * MB)) ; n = rng.choice((2 * MB, 2 * MB, 2 * MB - 0x1000, 4 * MB, 16 * MB, 200 * MB))
                if at + n > end - MB: break
                regions.append((at, n)); at += n
            regions.append((end, 0))
            mem, header = tree(regions)
            size = rng.choice((2 * MB, 2 * MB - 0x1000, 3 * MB, 192 * MB, 224 * MB, 6 << 30))
            align = 0x10000 if size < 2 * MB else 2 * MB
            with self.subTest(trial=trial, size=size):
                self.assertEqual(run(loop, mem, header, align, size), expect(regions, align, size, False))
                self.assertEqual(run(cut, mem, header, align, size), expect(regions, align, size, True))
        # edge topologies: 2-sentinel empty alias region, exact-fit touching the top sentinel, and left/right-skewed trees (exercises root-exit cbz and multi-step parent climbs)
        for label, regions, align, size in [
            ('two_sentinels_fit', [(base, 62 * MB), (end, 0)], 2 * MB, 2 * MB),
            ('two_sentinels_exact', [(base, 62 * MB), (end, 0)], 2 * MB, (5 << 30) - 62 * MB),
            ('two_sentinels_full', [(base, 62 * MB), (end, 0)], 2 * MB, 6 << 30),
            ('touching_regions', [(base, 62 * MB), (base + 62 * MB, 2 * MB), (base + 66 * MB, 2 * MB), (end, 0)], 2 * MB, 2 * MB),
            ('touching_top_sentinel', [(base, 62 * MB), (end - 4 * MB, 2 * MB), (end, 0)], 2 * MB, 2 * MB),
        ]:
            for shape in ('balanced', 'left', 'right'):
                mem, header = tree(regions, shape=shape)
                with self.subTest(edge=label, shape=shape):
                    self.assertEqual(run(loop, mem, header, align, size), expect(regions, align, size, False))
                    self.assertEqual(run(cut, mem, header, align, size), expect(regions, align, size, True))
        # two regions of 2 MB that touch, and a hole that holds a region exactly: only the cut search uses them
        regions = [(base, 62 * MB), (base + 62 * MB, 2 * MB), (base + 66 * MB, 2 * MB), (end, 0)]
        mem, header = tree(regions)
        self.assertEqual(run(cut, mem, header, 2 * MB, 2 * MB), base + 64 * MB)
        self.assertEqual(run(loop, mem, header, 2 * MB, 2 * MB), base + 70 * MB)
        # the locator finds the loop + +0xb4 exit once, propagates alias_only, and fails closed on duplicates, loop edits, or exit mismatches
        exit_words = list(struct.unpack('<2I', m._place_exit)) + [0x94000001]
        def place_fn(loop_bytes=loop, tail=None):
            tail = exit_words if tail is None else tail
            return [0xd503201f] * 10 + list(struct.unpack('<40I', loop_bytes)) + [0xd503201f] * 5 + tail + [0xd65f03c0]
        img = self._make_fde_image({0x400: place_fn()})
        rule = m.place()
        self.assertTrue(rule.get('alias_only'))
        alias_offs = set()
        cuts = nso_match.resolve(img, 0x2000, [rule], lambda _: None, red=False, alias_only=alias_offs)
        expected = [(0x400 + 40 + off, old, new) for off, old, new, _ in m._place_cuts]
        self.assertEqual([(c[0], c[1], c[2]) for c in cuts], expected)
        self.assertEqual(alias_offs, {o for o, _, _ in expected})
        twice = self._make_fde_image({0x400: place_fn(), 0x800: place_fn()})
        self.assertEqual(nso_match.resolve(twice, 0x2000, [rule], lambda _: None, red=False), [])
        changed = bytearray(loop); changed[0x30:0x34] = bytes.fromhex('1f2003d5')
        self.assertEqual(nso_match.resolve(self._make_fde_image({0x400: place_fn(changed)}), 0x2000, [rule], lambda _: None, red=False), [])
        self.assertEqual(nso_match.resolve(self._make_fde_image({0x400: place_fn(tail=[0xd503201f, 0xd503201f, 0x94000001])}), 0x2000, [rule], lambda _: None, red=False), [])
        self.assertEqual(nso_match.resolve(self._make_fde_image({0x400: place_fn(tail=exit_words[:2] + [0xd503201f])}), 0x2000, [rule], lambda _: None, red=False), [])

    def test_game_files_name_their_own_builds(self):
        for p, m in MODS.items():
            if p.name != 'patches.py' or not (p.parent / 'game.tsv').is_file(): continue
            own = builds_of(p.parent.name)
            for kind in ('CUTS', 'OBS', 'FRAME_STEP', 'STUBS', 'CAPABILITIES'):
                for bid in getattr(m, kind, {}):
                    self.assertIn(bid, own, f'{p}: {kind} of {bid}, which is no build of profile {p.parent.name}')
                    self.assertNotEqual(own[bid], 'sdk', f'{p}: {bid} is an sdk build; its patches go in dm/tools/sdk_patches.py')

    def test_sdk_file_names_sdk_builds(self):
        sdk = {bid for g in game.all_games() for bid, m in builds_of(g).items() if m == 'sdk'}
        m = MODS[REPO / 'dm/tools/sdk_patches.py']
        self.assertFalse(getattr(m, 'OBS', {}) or getattr(m, 'FRAME_STEP', {}) or getattr(m, 'STUBS', {}))
        for bid in getattr(m, 'CUTS', {}): self.assertIn(bid, sdk, f'sdk_patches.py: {bid} is no sdk build of any profile')


class ExternalRegistry(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp()); self.addCleanup(shutil.rmtree, self.tmp)
        self.tools = self.tmp / 'repo/tools'; self.tools.mkdir(parents=True)
        (self.tools / 'sdk_patches.py').write_text('')
        (self.tools / 'engine_patches.py').write_text('')
        self.gid = '0100000000000000'
        self.external = self.tmp / 'profiles'

    def patch_file(self, root, text):
        p = root / self.gid / 'patches.py'; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)
        return p

    def registry(self, roots=None, target="android"):
        ns: dict[str, Any] = dict(TARGET=target, __file__=str(self.tools / 'patch_nso.py'), os=os, glob=glob, importlib=importlib)   # exec adds the registry's tables to these globals
        with mock.patch.dict(os.environ, DM_GAMES_DIR=os.pathsep.join(map(str, roots or [self.external]))):
            exec(REGISTRY_CODE, ns)
        return ns['PATCHES'], ns['PATCH_WHERE']

    def test_external_registered_patches_are_loaded(self):
        bid = '5e' * 16
        p = self.patch_file(self.external, f"CUTS = {{'{bid}': []}}\nOBS = {{'{bid}': []}}\nFRAME_STEP = {{'{bid}': lambda ctx: None}}\n")
        tables, where = self.registry()
        for kind in ('CUTS', 'OBS', 'FRAME_STEP'):
            self.assertIn(bid, tables[kind]); self.assertEqual(Path(where[kind, bid]), p)

    def test_shared_rules_merge_by_module(self):
        (self.tools / 'sdk_patches.py').write_text("MATCH_CUTS = {'sdk': ['sdk rule']}\n")
        (self.tools / 'engine_patches.py').write_text("MATCH_CUTS = {'main': ['engine rule'], 'sdk': ['engine sdk rule']}\n")
        tables, _ = self.registry()
        self.assertEqual(tables['SDK_MATCH_CUTS'], {'sdk': ['sdk rule', 'engine sdk rule'], 'main': ['engine rule']})

    def test_deferred_placement_only_on_android(self):
        rules = [{'name': 'ordinary'}, {'name': 'placement', 'alias_only': True}]
        (self.tools / 'sdk_patches.py').write_text(f"MATCH_CUTS = {{'sdk': {rules!r}}}\n")
        for target, expected in [('apple', rules[:1]), ('android', rules)]:
            tables, _ = self.registry(target=target)
            self.assertEqual(tables['SDK_MATCH_CUTS']['sdk'], expected)

    def test_repository_patches_under_bracketed_directory(self):
        tools = self.tmp / 'game [0400486024DEC000][v131072]' / 'dm/tools'; tools.mkdir(parents=True)
        for f in ('sdk_patches.py', 'engine_patches.py'): (tools / f).write_text('')
        bid = '6a' * 16
        patch = self.patch_file(tools.parent / 'games', f"FRAME_STEP = {{'{bid}': lambda ctx: None}}\n")
        with mock.patch.object(self, 'tools', tools):
            tables, where = self.registry()
        self.assertIn(bid, tables['FRAME_STEP'])
        self.assertEqual(Path(where['FRAME_STEP', bid]).resolve(), patch.resolve())

    def test_derived_profile_keeps_repository_match_rules(self):
        self.patch_file(self.tools.parent / 'games', "MATCH_CUTS = {'main': ['repository']}\n")
        self.patch_file(self.external, "MATCH_CUTS = {'main': ['external']}\n")
        tables, _ = self.registry()
        self.assertEqual(tables['MATCH_CUTS'][self.gid], {'main': ['repository']})

    def test_frame_step_rules_are_scoped_like_match_rules(self):
        self.patch_file(self.tools.parent / 'games', "MATCH_FRAME_STEP = {'main': ['repository']}\n")
        self.patch_file(self.external, "MATCH_FRAME_STEP = {'main': ['external']}\n")
        tables, _ = self.registry()
        self.assertEqual(tables['MATCH_FRAME_STEP'][self.gid], {'main': ['repository']})

    def test_native_stub_rules_are_scoped_like_match_rules(self):
        self.patch_file(self.tools.parent / 'games', "MATCH_STUBS = {'main': ['repository']}\n")
        self.patch_file(self.external, "MATCH_STUBS = {'main': ['external']}\n")
        tables, _ = self.registry()
        self.assertEqual(tables['MATCH_STUBS'][self.gid], {'main': ['repository']})

    def test_external_rules_cannot_enroll_a_repository_profile(self):
        (self.tools.parent / 'games' / self.gid).mkdir(parents=True)
        self.patch_file(self.external, "MATCH_CUTS = {'main': ['external']}\n")
        tables, _ = self.registry()
        self.assertNotIn(self.gid, tables['MATCH_CUTS'])

    def test_provisional_profile_can_supply_match_rules(self):
        self.patch_file(self.external, "MATCH_CUTS = {'main': ['external']}\n")
        tables, _ = self.registry()
        self.assertEqual(tables['MATCH_CUTS'][self.gid], {'main': ['external']})

    def test_provisional_rules_follow_the_first_profile(self):
        second = self.tmp / 'second'
        self.patch_file(second, "MATCH_CUTS = {'main': ['second']}\n")
        first = self.patch_file(self.external, "MATCH_CUTS = {'main': ['first']}\n")
        tables, _ = self.registry([self.external, second])
        self.assertEqual(tables['MATCH_CUTS'][self.gid], {'main': ['first']})
        first.unlink()   # a selected profile with no rules must not inherit another directory's rules
        tables, _ = self.registry([self.external, second])
        self.assertNotIn(self.gid, tables['MATCH_CUTS'])

    def test_repeated_roots_do_not_load_a_file_twice(self):
        self.patch_file(self.external, "CUTS = {'" + '5e' * 16 + "': []}\n")
        alias = self.tmp / 'alias'; alias.symlink_to(self.external, target_is_directory=True)
        tables, _ = self.registry([self.external, self.external, alias])
        self.assertEqual(len(tables['CUTS']), 1)

    def test_distinct_files_cannot_claim_the_same_build(self):
        text = "CUTS = {'" + '5e' * 16 + "': []}\n"
        self.patch_file(self.tools.parent / 'games', text)
        self.patch_file(self.external, text)
        with self.assertRaisesRegex(AssertionError, 'in both'):
            self.registry()


class RewriteKey(unittest.TestCase):
    def test_patch_files_of_the_games_builds(self):
        spec = importlib.util.spec_from_file_location('build_ipa_from_nsp', REPO / 'scripts/build_ipa_from_nsp.py')
        nsp = importlib.util.module_from_spec(spec); spec.loader.exec_module(nsp)
        tmp = Path(tempfile.mkdtemp()); self.addCleanup(shutil.rmtree, tmp)
        gid = '0100ECD018EBE000'   # Paper Mario: The Thousand-Year Door: a main in its own patches.py, an sdk build in sdk_patches.py
        for bid, m in builds_of(gid).items():
            if m in ('main', 'sdk'): (tmp / m).write_bytes(b'NSO0' + bytes(0x3c) + bytes.fromhex(bid))
        got = nsp.patch_files(REPO, tmp, ['main', 'sdk'])
        self.assertEqual(got, [REPO / 'dm/tools/sdk_patches.py', REPO / 'dm/tools/engine_patches.py', REPO / 'dm/games' / gid / 'patches.py'])
        (tmp / 'main').write_bytes(b'NSO0' + bytes(0x3c) + bytes(16)); (tmp / 'sdk').write_bytes(b'NSO0' + bytes(0x3c) + bytes(16))
        sdk_wide = [REPO / 'dm/tools/sdk_patches.py', REPO / 'dm/tools/engine_patches.py']   # their SDK-wide and engine-wide MATCH_CUTS apply to any build, so they always count
        self.assertEqual(nsp.patch_files(REPO, tmp, ['main', 'sdk']), sdk_wide)   # an unregistered build: no game's patch file counts
        self.assertEqual(nsp.patch_files(REPO, tmp, ['main', 'sdk'], gid), sdk_wide + [REPO / 'dm/games' / gid / 'patches.py'])
        g = game.load(gid)
        self.assertNotIn(REPO / 'dm/games' / gid / 'patches.py', nsp.profile_files(g))   # only the rewrite step reads it

    def test_patch_files_of_a_provisional_profile(self):
        spec = importlib.util.spec_from_file_location('build_ipa_from_nsp', REPO / 'scripts/build_ipa_from_nsp.py')
        nsp = importlib.util.module_from_spec(spec); spec.loader.exec_module(nsp)
        tmp = Path(tempfile.mkdtemp()); self.addCleanup(shutil.rmtree, tmp)
        bid = '5e' * 16   # a build that no repository profile knows
        (tmp / 'exe').mkdir(); (tmp / 'exe/main').write_bytes(b'NSO0' + bytes(0x3c) + bytes.fromhex(bid))
        mine, other = tmp / 'profiles/0100000000000000/patches.py', tmp / 'profiles/0100000000000001/patches.py'
        for f, text in ((mine, f"CUTS = {{'{bid}': []}}\n"), (other, "CUTS = {'" + '6f' * 16 + "': []}\n")):
            f.parent.mkdir(parents=True); f.write_text(text)
        sdk_wide = [REPO / 'dm/tools/sdk_patches.py', REPO / 'dm/tools/engine_patches.py']
        with mock.patch.dict(os.environ, {'DM_GAMES_DIR': str(tmp / 'profiles')}):
            self.assertEqual(nsp.patch_files(REPO, tmp / 'exe', ['main']), sdk_wide + [mine])   # of the games' files, only the one that names the module's build
            self.assertEqual(nsp.patch_files(REPO, tmp / 'exe', ['main'], '0100000000000001'), sdk_wide + [mine, other])   # the selected game's file counts for any build
        with mock.patch.dict(os.environ, {'DM_GAMES_DIR': ''}):
            self.assertEqual(nsp.patch_files(REPO, tmp / 'exe', ['main']), sdk_wide)
        with mock.patch.dict(os.environ, {'DM_GAMES_DIR': os.pathsep.join([str(tmp / 'profiles')] * 2)}):
            self.assertEqual(nsp.patch_files(REPO, tmp / 'exe', ['main']), sdk_wide + [mine])

    SMO = [REPO / 'dm/games' / gid / 'patches.py' for gid in ('0100000000010000', '0400000000010000')]   # Super Mario Odyssey, its Switch 2 Edition

    def test_smo_opening_init_order_is_per_profile(self):
        # The fix is each Odyssey profile's own code: the two patches.py are the same file but for the MATCH_STUBS line, and what a rule runs is in that file or in a rewriter
        # file (pack_android.REWRITER). A pack's rewrite key hashes both, so a change to the fix redoes the two games' packs; no other game's key reads it
        sys.path.insert(0, str(REPO / 'scripts'))
        import pack_android
        a, b = (p.read_text().splitlines() for p in self.SMO)
        self.assertEqual(len(a), len(b))
        self.assertEqual([(x.split("build_id='")[0], y.split("build_id='")[0]) for x, y in zip(a, b) if x != y], [("MATCH_STUBS = {'main': [dict(smo_opening_init_order, ",) * 2])
        tmp = Path(tempfile.mkdtemp()); self.addCleanup(shutil.rmtree, tmp)
        (tmp / 'main').write_bytes(b'a module')

        def key_reads(gid):   # the repository files a game's rewrite key hashes
            read = []; read_bytes = Path.read_bytes
            with mock.patch.object(Path, 'read_bytes', autospec=True, side_effect=lambda f: (read.append(f), read_bytes(f))[1]):
                pack_android.rewrite_key(tmp / 'main', game.load(gid))
            return {f for f in read if f.is_relative_to(REPO)}

        for p in self.SMO:
            reads = key_reads(p.parent.name)
            self.assertIn(p, reads)
            for v in vars(MODS[p]).values():   # the file's own functions and what it imports from the repository
                src = getattr(getattr(v, '__code__', None), 'co_filename', None) or getattr(v, '__file__', None)
                if src and Path(src).is_relative_to(REPO): self.assertIn(Path(src), reads, f'{p}: {src} is not in the rewrite key')
        for gid in ('040074A01BF12000', '0100ECD018EBE000'):   # Donkey Kong Bananza, Paper Mario: The Thousand-Year Door
            for f in key_reads(gid): self.assertNotIn(b'smo_opening_init_order', f.read_bytes(), f'{gid}: its rewrite key reads {f}')

    def test_smo_opening_init_order_locator(self):
        import types
        import nso_asm
        from nso_match import MatchError, validate_stub

        builds = {'0100000000010000': 'b424be150a8e7d78701cbe7a439d9ebf', '0400000000010000': 'dfc5bb2d13bddab19e37f703dc40dff8'}
        for p in self.SMO:   # each profile binds its copy of the rule to its registered main build
            m = MODS[p]
            rule, = m.MATCH_STUBS['main']
            self.assertEqual(rule, dict(m.smo_opening_init_order, build_id=builds[p.parent.name]))
            validate_stub(rule)
            self.assertEqual(m.BINDING, m.smo_opening_init_order_binding)
        locate, stub = rule['locate'], rule['stub']

        def adrp_add(rd, pc, target):
            return [nso_asm.ADRP(rd, pc, target), nso_asm.ADDI(rd, rd, target & 0xfff)]

        def build(
            *,
            this_reg=19,
            seq_off=0x18,
            init_thr_off=0x68,
            done_off=0x1f8,
            thr_done_off=0x18,
            shrink_wrapped_init=True,
            align_is_done_16=False,
            interleave_seq_adrp=False,
            orr_3c_with_mov_x0=False,
            drop_init_str=False,
            drop_done_store=False,
            done_store_base=19,
            done_store_reg=8,
            done_value=1,
            done_skip_save_this=False,
            done_bl_before_store=False,
            bad_is_done=False,
            drop_start_after_create=False,
            drop_scene_store=False,
            scene_store_reg=20,
            scene_store_val_zero=False,
            clear_scene_after=False,
            paired_scene=False,
        ):
            scene_off = seq_off + 8
            is_first_fn = 0x800
            create_scene_fn = 0x810
            ge_step_fn = 0x820
            demo_ctor_fn = 0x900
            seq_init_fn = 0xa00
            init_sys_fn = 0xb00
            start_fn = 0xc00
            is_done_fn = 0xc30 if align_is_done_16 else 0xc24
            exe_start_fn = 0xd00

            str_demo = 0x5100
            str_init = 0x5120
            str_seq = 0x5140
            got_slot = 0x7080

            demo_w = adrp_add(1, demo_ctor_fn, str_demo) + [0xd65f03c0]
            seq_init_w = (
                adrp_add(10, seq_init_fn, str_init)
                + [
                    nso_asm.ADRP(9, seq_init_fn + 8, got_slot),
                    nso_asm.LDRX(9, 9, (got_slot & 0xfff) // 8),
                    nso_asm.BL(seq_init_fn + 16, demo_ctor_fn),
                    0xd65f03c0,
                ]
            )
            done_val_insn = 0x52800008 | (done_value << 5)  # movz w8, #done_value
            done_store_insn = (
                0xd503201f
                if drop_done_store
                else (0x39000000 | (done_off << 10) | (done_store_base << 5) | done_store_reg)
            )
            if shrink_wrapped_init:
                init_sys_w = [
                    0x39400008 | (done_off << 10),        # ldrb w8, [x0, #done_off]
                    0x34000048,                           # cbz w8, +8 (init_sys_fn + 12)
                    0xd65f03c0,                           # ret
                ]
                if not done_skip_save_this:
                    init_sys_w.append(nso_asm.MOVX(19, 0))
                if done_bl_before_store:
                    init_sys_w.append(nso_asm.BL(init_sys_fn + len(init_sys_w) * 4, is_first_fn))
                init_sys_w.extend([
                    done_val_insn,
                    done_store_insn,
                    0xd65f03c0,
                ])
            else:
                init_sys_w = [
                    0xd503201f,                           # prologue nop
                    nso_asm.MOVX(19, 0),                  # mov x19, x0
                    0x39400268 | (done_off << 10),        # ldrb w8, [x19, #done_off]
                    0x35000068,                           # cbnz w8, +12 (epilogue at +24)
                    done_val_insn,
                    done_store_insn,
                    0xd503201f,                           # epilogue nop
                    0xd65f03c0,                           # ret
                ]
            start_w = [
                0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f,
                0xd63f0100,                           # blr x8
                0x3900027f | (thr_done_off << 10),    # strb wzr, [x19, #thr_done_off]
                0xd503201f, 0xd503201f,
                0xd65f03c0,
            ]
            is_done_w = [
                0x39400000 | (((thr_done_off + 1) if bad_is_done else thr_done_off) << 10),
                0xd65f03c0,
            ]

            exe_w = [
                nso_asm.MOVX(this_reg, 0),
                nso_asm.BL(exe_start_fn + 4, is_first_fn),
                0,  # +8: tbz w0, #0, check_60f
                (0xd2800000 | scene_store_reg) if scene_store_val_zero else 0xd503201f,  # +12: body
                (0xd503201f if drop_scene_store else
                 0xa9000009 | ((seq_off // 8) << 15) | (scene_store_reg << 10) | (this_reg << 5)
                 if paired_scene else nso_asm.STRX(scene_store_reg, this_reg, scene_off // 8)),
                *(
                    [nso_asm.STRX(31, this_reg, scene_off // 8)]
                    if clear_scene_after
                    else []
                ),
                0xa9400408 | (((seq_off // 8) & 0x7f) << 15) | (this_reg << 5),  # ldp x8, x1, [xThis, #seq_off]
            ]
            if interleave_seq_adrp:
                adrp_pc = exe_start_fn + len(exe_w) * 4
                exe_w.extend([
                    nso_asm.ADRP(5, adrp_pc, str_seq),
                    0x9a8903e0,  # csel x0, xzr, x9, eq (interleaved)
                    nso_asm.ADDI(5, 5, str_seq & 0xfff),
                ])
            else:
                exe_w.extend(adrp_add(5, exe_start_fn + len(exe_w) * 4, str_seq))
            create_i = len(exe_w)
            exe_w.append(nso_asm.BL(exe_start_fn + create_i * 4, create_scene_fn))
            exe_w.append(nso_asm.LDRX(0, this_reg, init_thr_off // 8))
            start_call_i = len(exe_w)
            exe_w.append(0xd503201f if drop_start_after_create else nso_asm.BL(exe_start_fn + start_call_i * 4, start_fn))
            exe_w.append(0xd503201f)
            check_60f_i = len(exe_w)
            if orr_3c_with_mov_x0:
                exe_w.extend([
                    0x321e0fe1,                            # orr w1, wzr, #0x3c
                    0xaa0003e0 | (this_reg << 16),         # mov x0, xThis
                    nso_asm.BL(exe_start_fn + (check_60f_i + 2) * 4, ge_step_fn),
                    0,                                     # tbz w0, #0, epilogue
                    0xd503201f,
                ])
                tbz_ep_i = check_60f_i + 3
            else:
                exe_w.extend([
                    0x52800781,                            # movz w1, #0x3c
                    nso_asm.BL(exe_start_fn + (check_60f_i + 1) * 4, ge_step_fn),
                    0,                                     # tbz w0, #0, epilogue
                    0xd503201f,
                ])
                tbz_ep_i = check_60f_i + 2
            epilogue_i = len(exe_w)
            exe_w.extend([0xd503201f, 0xd65f0fff])  # retab

            exe_w[2] = 0x36000000 | (((check_60f_i - 2) & 0x3fff) << 5)
            exe_w[tbz_ep_i] = 0x36000000 | (((epilogue_i - tbz_ep_i) & 0x3fff) << 5)

            cw = [
                (is_first_fn, [0xd65f03c0]),
                (create_scene_fn, [0xd65f03c0]),
                (ge_step_fn, [0xd65f03c0]),
                (demo_ctor_fn, demo_w),
                (seq_init_fn, seq_init_w),
                (init_sys_fn, init_sys_w),
                (start_fn, start_w),
                (is_done_fn, is_done_w),
                (exe_start_fn, exe_w),
            ]
            funcs = {addr: addr + len(ws) * 4 for addr, ws in cw}
            ro = [
                (str_demo, b'StartOpeningDemo\x00'),
                (str_seq, b'Sequence=ProductSequence\x00'),
            ]
            if not drop_init_str:
                ro.append((str_init, b'InitSystem\x00'))
            mod = _synth_module(
                funcs=funcs, code_writes=cw, ro_writes=ro,
                relas=[(got_slot, init_sys_fn)], text_end=0x2000, img_size=0x8000,
            )
            return mod, exe_start_fn, init_sys_fn, start_fn, is_done_fn, start_call_i * 4

        # Positive 1: canonical Switch 2 1.4.1 shape.
        mod1, exe1, init1, start1, is_done1, sc1 = build()
        got_fn, found1, others1 = locate(mod1)
        self.assertEqual(got_fn, exe1)
        self.assertEqual(others1, {
            'InitSystem functor': init1,
            'AsyncFunctorThread::start': start1,
            'AsyncFunctorThread::isDone': is_done1,
        })
        self.assertEqual(
            (found1['this_reg'], found1['seq_off'], found1['scene_off'], found1['init_thr_off'], found1['done_off'], found1['thr_done_off']),
            (19, 0x18, 0x20, 0x68, 0x1f8, 0x18),
        )

        # Positive 2: Switch 1 1.0.0/1.4.1 compiler variants (non-shrink-wrapped initSystem, 16-byte aligned isDone,
        # interleaved adrp+add, orr #0x3c + mov x0, xThis) + shifted register/offsets + stub emission check.
        mod2, exe2, _, start2, is_done2, sc2 = build(
            this_reg=22, seq_off=0x28, init_thr_off=0x78, done_off=0x1e8, thr_done_off=0x20,
            shrink_wrapped_init=False, align_is_done_16=True, interleave_seq_adrp=True, orr_3c_with_mov_x0=True,
        )
        got_fn2, found2, others2 = locate(mod2)
        self.assertEqual(got_fn2, exe2)
        self.assertEqual(
            (found2['this_reg'], found2['seq_off'], found2['scene_off'], found2['init_thr_off'], found2['done_off'], found2['thr_done_off']),
            (22, 0x28, 0x30, 0x78, 0x1e8, 0x20),
        )
        emitted, puts, sites = [], [], []
        area = [0x10000]
        def emit(w):
            emitted.append(w)
            area[0] += 4
        ctx = types.SimpleNamespace(
            here=lambda: area[0], emit=emit, base=got_fn2, others=others2, found=found2,
            site=lambda a, orig: sites.append((a, orig)), put=lambda a, ws, why: puts.append((a, ws)),
        )
        stub(ctx)
        # Every word, encoded here by hand: a wrong branch target in the stub is the race back, or a wait that never ends
        S, tbz = 0x10000, got_fn2 + found2['tbz_delta']
        body, check_60f, epilogue = tbz + 4, got_fn2 + found2['check_60f_delta'], got_fn2 + found2['epilogue_delta']
        rel = lambda at, to, bits: ((to - at) >> 2) & ((1 << bits) - 1)
        b = lambda at, to: 0x14000000 | rel(at, to, 26)
        bl = lambda at, to: 0x94000000 | rel(at, to, 26)
        cb = lambda op, rt, at, to: op | rel(at, to, 19) << 5 | rt   # 0x34 cbz w, 0xb4 cbz x, 0x35 cbnz w
        ldr = lambda rt, rn, off: 0xf9400000 | (off // 8) << 10 | rn << 5 | rt
        self.assertEqual(emitted, [
            cb(0x34000000, 0, S, S + 0x20),                  # not the first step: to the scene check
            ldr(8, 22, 0x28), 0x39400000 | 0x1e8 << 10 | 8 << 5 | 8,   # the sequence's InitSystem-done byte
            cb(0x34000000, 8, S + 0x0c, S + 0x14),
            b(S + 0x10, body),                               # done already: the game's own first step
            ldr(0, 22, 0x78), bl(S + 0x18, start2), b(S + 0x1c, epilogue),   # else start InitSystem alone and leave
            ldr(8, 22, 0x30), cb(0xb4000000, 8, S + 0x24, S + 0x2c),
            b(S + 0x28, check_60f),                          # the scene exists: the game's later steps
            ldr(0, 22, 0x78), bl(S + 0x30, is_done2), cb(0x35000000, 0, S + 0x34, S + 0x3c),
            b(S + 0x38, epilogue),                           # InitSystem still runs: leave
            0xd5033bbf, b(S + 0x40, body),                   # dmb ish; InitSystem done: the game's first step now
        ])
        self.assertEqual(puts, [(tbz, [b(tbz, S)]), (got_fn2 + sc2, [nso_asm.NOP])])
        self.assertEqual(sites, [(tbz, found2['tbz_orig']), (got_fn2 + sc2, found2['start_call_orig'])])   # both sites checked against what was located

        # Positive 3: shrink-wrapped leaf body storing done byte directly through x0 before any call.
        mod3, exe3, _, _, _, _ = build(done_skip_save_this=True, done_store_base=0)
        self.assertEqual(locate(mod3)[0], exe3)
        paired, exe4, _, _, _, _ = build(paired_scene=True)
        self.assertEqual(locate(paired)[0], exe4)

        # Fail-closed cases.
        for label, bad_mod in (
            ('missing_init_str', build(drop_init_str=True)[0]),
            ('missing_done_store', build(drop_done_store=True)[0]),
            ('missing_done_store_non_shrink', build(shrink_wrapped_init=False, drop_done_store=True)[0]),
            ('done_store_wrong_object', build(done_store_base=20)[0]),
            ('done_store_wrong_object_non_shrink', build(shrink_wrapped_init=False, done_store_base=20)[0]),
            ('done_store_cleared_wzr', build(done_store_reg=31)[0]),
            ('done_store_cleared_wzr_wrong_object', build(done_store_base=20, done_store_reg=31)[0]),
            ('done_store_cleared_wzr_non_shrink', build(shrink_wrapped_init=False, done_store_reg=31)[0]),
            ('done_store_cleared_mov_zero', build(done_value=0)[0]),
            ('done_store_truncated_to_zero', build(done_value=256)[0]),
            ('null_scene_in_pair', build(paired_scene=True, scene_store_reg=31)[0]),
            ('done_store_x0_after_call', build(done_skip_save_this=True, done_bl_before_store=True, done_store_base=0)[0]),
            ('mismatched_is_done', build(bad_is_done=True)[0]),
            ('missing_start_call', build(drop_start_after_create=True)[0]),
            ('missing_scene_store', build(drop_scene_store=True)[0]),
            ('null_scene_store_xzr', build(scene_store_reg=31)[0]),
            ('null_scene_store_mov_zero', build(scene_store_val_zero=True)[0]),
            ('scene_store_cleared_after', build(clear_scene_after=True)[0]),
        ):
            with self.subTest(label=label):
                with self.assertRaises(MatchError):
                    locate(bad_mod)


def _synth_module(*, funcs, code_writes=(), ro_writes=(), relas=(), text_end=0x2000, img_size=0x6000):
    """Build a minimal synthetic Module with MOD0, DT_RELA, code, and rodata."""
    import struct
    img = bytearray(img_size)
    # MOD0 at 0x10 pointing to DT_DYNAMIC at text_end + 0x100
    dyn = text_end + 0x100
    struct.pack_into('<I', img, 4, 0x10)
    img[0x10:0x14] = b'MOD0'
    struct.pack_into('<i', img, 0x14, dyn - 0x10)
    rela_base = text_end + 0xd00
    for off, words in code_writes:
        struct.pack_into(f'<{len(words)}I', img, off, *words)
    for off, data in ro_writes:
        img[off:off + len(data)] = data
    dyn_entries = []
    if relas:
        dyn_entries.extend([(7, rela_base), (8, 24 * len(relas))])
        for idx, (slot, target) in enumerate(relas):
            struct.pack_into('<QQq', img, rela_base + idx * 24, slot, 1027, target)
    if dyn_entries:
        dyn_entries.append((0, 0))
        for i, (t, v) in enumerate(dyn_entries):
            struct.pack_into('<qQ', img, dyn + i * 16, t, v)
    from nso_match import Image
    mod = Image.__new__(Image)
    mod.image, mod.text_end, mod.functions = bytes(img), text_end, dict(funcs)
    mod.imports, mod.bodies, mod.fingerprints = None, {}, {}
    return mod


if __name__ == '__main__':
    unittest.main()
