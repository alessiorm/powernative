#!/usr/bin/env python3
"""linux/appimage/layer_watch.py without a game or a build: the guards (available memory, the folder's quota, the 1 GiB the disk keeps) hold before the starter list is extracted as
well as before a build, also when the layer folder already holds files; a starter list that waited for memory is written once there is enough; the folder is counted as
shader_layer.py counts it, so both agree on the quota. What is pending is what shader_layer.py would build (new pairs of built shaders, the older built.tsv); a failing build is tried
again less and less often; Prepare's exit code tells a failure from a guard; a stopped watcher leaves no tool running."""
import contextlib
import io
import os
import signal
import subprocess
import sys
import tempfile
import time
import types
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(REPO / 'linux/appimage'), str(REPO / 'dm/gfx/tools'), str(REPO / 'dm/games')]
GAME, CHAIN, MIB, GIB = '0400C3F00006E000', '0123456789ab', 1 << 20, 1 << 30
if sys.platform != 'linux': raise unittest.SkipTest('a Linux tool')   # (fcntl, /proc)
import layer_watch as W   # noqa: E402


class LayerWatch(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory(); self.addCleanup(t.cleanup)
        self.src, self.root, self.log = Path(t.name) / 'src', Path(t.name) / 'layer', Path(t.name) / 'log'
        first = self.src / 'dm/games' / GAME / 'shader_first.tsv'; first.parent.mkdir(parents=True); first.write_text('0' * 16 + '\tvertex\n')
        self.root.mkdir(); self.ran = []; self.mem = [4000]; self.free = 10 * GIB; self.ticks = 3; self.now = 0.0; self.rc = 0; self.fails = None
        self.enterContext(patch.object(W, 'mem_available_mib', lambda: self.mem.pop(0) if len(self.mem) > 1 else self.mem[0]))
        self.enterContext(patch.object(W.shutil, 'disk_usage', lambda p: types.SimpleNamespace(free=self.free)))
        self.enterContext(patch.object(W.time, 'sleep', self.sleep)); self.enterContext(patch.object(W.time, 'monotonic', lambda: self.now))
        self.enterContext(patch.object(W, 'alive', self.alive))
        self.enterContext(patch.dict(os.environ))
        for k in ('NX_LAYER_MIN_MB', 'NX_LAYER_STOP_MB', 'NX_LAYER_MAX_MB'): os.environ.pop(k, None)

    def sleep(self, s): self.now += s

    def alive(self, pid): self.ticks -= 1; return self.ticks >= 0

    def fill(self, rel, size):
        p = self.root / rel; p.parent.mkdir(parents=True, exist_ok=True)
        with open(p, 'wb') as f: f.truncate(size)

    def tool(self, watch, args):
        """stands in for Watch.run: the starter list leaves one request, a build settles every request"""
        check = args[0] == 'shader_layer.py' and '--build' not in args
        self.ran.append('check' if check else args[0]); watch.last_out = ''
        if check:   # (shader_layer.py recover_payloads: what a stopped build left behind goes before its quota check)
            for f in (self.root / f'lib/v-{CHAIN}').glob('dmsh_vk.lib.blob-*'): f.unlink()
            return 3 if W.folder_bytes(str(self.root), CHAIN) > int(args[args.index('--max-bytes') + 1]) else 0
        if args[0] == 'shader_seed.py': self.fill('req/' + '0' * 16 + '.ctl', 216); watch.last_out = 'seeded 1 requests\n'
        else:
            if self.fails: watch.last_out = 'no such translator\n'; return self.fails
            self.cap = int(args[args.index('--max-bytes') + 1])
            self.fill(f'lib/v-{CHAIN}/dmsh_vk.lib', 100)
            (self.root / f'lib/v-{CHAIN}/built.tsv').write_text(''.join(f'{f.stem}\tok\n' for f in (self.root / 'req').glob('*.ctl')))
        return 0

    def watch(self, prepare=True, seed=True):
        argv = ['layer_watch.py', '--game', GAME, '--root', str(self.root), '--src', str(self.src), '--env', str(self.src), '--log', str(self.log), '--chain', CHAIN]
        argv += (['--prepare'] if prepare else ['--host-pid', '1']) + (['--seed-romfs', 'x.nup'] if seed else [])
        def run(watch, args, label): return self.tool(watch, args)
        with patch.object(sys, 'argv', argv), patch.object(W.Watch, 'run', run), patch.object(W.signal, 'signal'):
            self.rc = W.main()
        if not prepare: self.assertEqual(self.rc, 0)
        log = self.log.read_text(); self.assertNotIn('stopped by an error', log)
        return log

    def both(self):
        """Prepare, then the same beside a game"""
        for prepare in (True, False):
            with self.subTest(prepare=prepare): self.ran.clear(); self.ticks = 3; yield prepare

    def test_the_list_then_a_build(self):
        self.watch()
        self.assertEqual(self.ran, ['shader_seed.py', 'shader_layer.py'])
        self.assertTrue((self.root / f'.seeded-{CHAIN}').exists())

    def test_low_memory_starts_no_extraction(self):
        self.mem = [499]
        for prepare in self.both():
            log = self.watch(prepare)
            self.assertEqual(self.ran, []); self.assertIn(('is left for the first start' if prepare else 'waits') + ': 499 MiB available', log)
        self.mem = [500]; self.ticks = 3; self.watch(); self.assertEqual(self.ran, ['shader_seed.py', 'shader_layer.py'])

    def test_the_list_is_written_once_memory_is_back(self):
        self.mem = [400, 400, 4000]; self.watch(prepare=False)
        self.assertEqual(self.ran, ['shader_seed.py', 'shader_layer.py'])

    def test_quota_zero_starts_no_extraction(self):
        os.environ['NX_LAYER_MAX_MB'] = '0'
        for prepare in self.both(): self.assertIn('NX_LAYER_MAX_MB is 0', self.watch(prepare)); self.assertEqual(self.ran, [])

    def test_a_full_folder_starts_no_extraction(self):
        os.environ['NX_LAYER_MAX_MB'] = '1'; self.fill(f'lib/v-{CHAIN}/dmsh_vk.lib', MIB)
        for prepare in self.both(): self.assertIn('the shader folder is full', self.watch(prepare)); self.assertEqual(self.ran, ['check'])

    def test_a_folder_full_of_leftovers_is_cleared(self):
        os.environ['NX_LAYER_MAX_MB'] = '1'; self.fill(f'lib/v-{CHAIN}/dmsh_vk.lib.blob-' + '0' * 16, 3 * MIB)
        self.watch(); self.assertEqual(self.ran, ['check', 'shader_seed.py', 'shader_layer.py'])

    def test_the_disk_keeps_1_gib_with_a_nonempty_folder(self):
        self.fill(f'lib/v-{CHAIN}/dmsh_vk.lib', 300 * MIB); self.fill('req/' + '1' * 16 + '.ctl', 216)   # (a request waits, so only the guard stops the build)
        for self.free in (GIB, GIB - 1, 900 * MIB):
            for prepare in self.both():
                for seed in (True, False): self.assertIn('the disk keeps 1 GiB free', self.watch(prepare, seed)); self.assertEqual(self.ran, [])
        self.free = GIB + MIB; self.watch(seed=False)
        self.assertEqual(self.ran, ['shader_layer.py']); self.assertEqual(self.cap, 301 * MIB + 216)

    def test_the_folder_is_counted_as_shader_layer_counts_it(self):
        os.environ.setdefault('DM_GAME', GAME)   # (shader_split.py reads a profile when imported)
        import shader_layer as L
        self.fill('req/' + '1' * 16 + '.code', 1000); self.fill('lib/notes.txt', 7); self.fill('own', 11)
        self.fill(f'lib/v-{CHAIN}/results/a', 5000); self.fill('lib/v-ffffffffffff/dmsh_vk.lib', 70000); self.fill(f'lib/v-{CHAIN}/v-x/b', 13)
        self.assertEqual(W.folder_bytes(str(self.root), CHAIN), 6031)
        self.assertEqual(W.folder_bytes(str(self.root), CHAIN), L.layer_bytes(self.root, CHAIN))
        # at the quota shader_layer.py still builds, a byte past it it does not: the other version's folder is no reason for either to stop
        with patch.object(L, 'chain_version', lambda: CHAIN), patch.object(L, 'recover_payloads', lambda d: None), contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(L.main(['--game', GAME, '--root', str(self.root), '--max-bytes', '6030']), 3)
            self.assertEqual(L.main(['--game', GAME, '--root', str(self.root), '--max-bytes', '6031']), 0)
        self.assertIn('past its quota', out.getvalue())


    # ---- what is pending, against shader_layer.py itself
    K = ('1' * 16, '2' * 16, '3' * 16)

    def builder_says(self):
        """whether shader_layer.py would build something from these folders (its own main, up to the build)"""
        os.environ.setdefault('DM_GAME', GAME)
        import shader_layer as L
        def requests(req, game):
            out = {k: (b'', None, 'vs') for k in self.K if (Path(req) / f'{k}.ctl').is_file()}; p = Path(req) / 'pairs.tsv'
            return out, [], [tuple(x.split('\t')) for x in (p.read_text().splitlines() if p.is_file() else []) if x.count('\t') == 1 and all(k in out for k in x.split('\t'))]
        with patch.object(L, 'chain_version', lambda: CHAIN), patch.object(L, 'read_requests', requests), patch.object(L, 'make_inputs', lambda *a: ('pkg', Path('profile'))), \
             contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(L.main(['--game', GAME, '--root', str(self.root)]), 0)
        return 'package' in out.getvalue()

    def pending(self, n):
        self.assertEqual(len(W.pending(str(self.root), CHAIN)), n); self.assertEqual(self.builder_says(), n > 0); self.assertEqual(W.counts(str(self.root), CHAIN, str(REPO))[1], n)

    def put(self, rel, text): p = self.root / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)

    def test_a_new_pair_of_built_shaders_is_pending(self):
        a, b, c = self.K; built = f'lib/v-{CHAIN}/built.tsv'
        for k in (a, b): self.fill(f'req/{k}.ctl', 8)
        self.pending(2); self.put(built, f'{a}\tok\t{CHAIN}\n{b}\tok\t{CHAIN}\n'); self.pending(0)
        self.put('req/pairs.tsv', f'{a}\t{b}\n'); self.pending(1)
        self.put('req/pairs.tsv', f'{a}\t{b}\n{a}\t{c}\n{a}\n'); self.pending(1)   # (a shader never asked for, a line cut short)
        self.put(f'lib/v-{CHAIN}/built_pairs.tsv', f'{a}\t{b}\n'); self.pending(0)
        self.fill(f'req/{c}.ctl', 8); self.put(built, f'{a}\tok\t{CHAIN}\n{b}\tok\t{CHAIN}\n{c}\tfail\t{CHAIN}\n'); self.pending(0)   # (a failed shader has no pairs)
        self.put(built, f'{a}\tok\t{CHAIN}\n{b}\tok\t{CHAIN}\n{c}\tfail\tffffffffffff\n'); self.pending(1)

    def test_older_tools_that_build_no_pairs(self):
        a, b, _ = self.K
        for k in (a, b): self.fill(f'req/{k}.ctl', 8)
        self.put(f'lib/v-{CHAIN}/built.tsv', f'{a}\tok\t{CHAIN}\n{b}\tok\t{CHAIN}\n'); self.put('req/pairs.tsv', f'{a}\t{b}\n')
        tool = self.src / 'dm/gfx/tools/shader_layer.py'; tool.parent.mkdir(parents=True); tool.write_text('')
        self.watch(prepare=False, seed=False); self.assertEqual(self.ran, []); self.assertEqual(W.counts(str(self.root), CHAIN, str(self.src)), (2, 0))
        tool.write_text("BUILT_PAIRS = 'built_pairs.tsv'"); self.ticks = 1; self.watch(prepare=False, seed=False); self.assertEqual(self.ran, ['shader_layer.py'])

    def test_the_older_built_list_settles_this_versions_requests(self):
        a, b, _ = self.K
        for k in (a, b): self.fill(f'req/{k}.ctl', 8)
        self.put('built.tsv', f'{a}\tok\t{CHAIN}\n{b}\tfail\t{CHAIN}\n'); self.pending(0)
        self.assertEqual(self.watch(prepare=False, seed=False).count('a build'), 0); self.assertEqual(self.ran, [])
        self.put('built.tsv', f'{a}\tok\tffffffffffff\n{b}\tok\t{CHAIN}\n'); self.pending(1)
        self.put(f'lib/v-{CHAIN}/built.tsv', f'{a}\tok\t{CHAIN}\n'); self.pending(1)   # (this version's own list wins)

    # ---- failures
    def test_a_failing_build_is_tried_less_and_less_often(self):
        self.fill('req/' + self.K[0] + '.ctl', 8); self.fails = 1; self.ticks = 60   # 5 minutes
        log = self.watch(prepare=False, seed=False)
        self.assertEqual(len(self.ran), 3); self.assertIn('no such translator', log)   # at 0, 1 and 3 minutes
        self.assertIn('no such translator', Path(W.failed_mark(str(self.root), CHAIN)).read_text())

    def test_changed_requests_are_tried_soon_after_a_failure(self):
        self.fill('req/' + self.K[0] + '.ctl', 8); self.fails = 1; self.ticks = 10; tool = self.tool; at = []
        def mended(watch, args):
            at.append(self.now)
            if len(at) == 2: self.fails = None
            return tool(watch, args)
        def sleep(s):
            self.now += s
            if self.now == 10: self.fill('req/' + self.K[1] + '.ctl', 8)
        with patch.object(self, 'tool', mended), patch.object(W.time, 'sleep', sleep): self.watch(prepare=False, seed=False)
        self.assertEqual(at, [0, W.RETRY_NEW_S]); self.assertFalse(Path(W.failed_mark(str(self.root), CHAIN)).exists())

    def test_prepare_tells_a_failure_from_a_guard(self):
        self.mem = [100]; self.watch(); self.assertEqual(self.rc, W.PUT_OFF)
        self.mem = [4000]; self.fails = 1; self.watch(); self.assertEqual(self.rc, W.TOOL_ERROR)
        self.fails = 3; self.watch(); self.assertEqual(self.rc, W.PUT_OFF)
        self.fails = None; self.watch(); self.assertEqual(self.rc, 0)

    def test_a_starter_list_stopped_for_memory_is_put_off(self):
        with patch.object(self, 'tool', lambda w, a: None): self.watch(); self.assertEqual(self.rc, W.PUT_OFF)
        tool, n = self.tool, []
        with patch.object(self, 'tool', lambda w, a: tool(w, a) if n else n.append(1)): self.watch(prepare=False)
        self.assertEqual(self.ran, ['shader_seed.py', 'shader_layer.py'])

    def test_a_failed_starter_list_stays_on_the_card(self):
        self.fill('req/' + self.K[0] + '.ctl', 8); tool = self.tool; mark = Path(W.failed_mark(str(self.root), CHAIN))
        def seed_fails(w, a):
            if a[0] != 'shader_seed.py': return tool(w, a)
            w.last_out = 'no romfs'; return 2
        with patch.object(self, 'tool', seed_fails): self.watch(prepare=False)
        self.assertEqual(self.ran, ['shader_layer.py']); self.assertIn('no romfs', mark.read_text())
        self.watch(prepare=False); self.assertFalse(mark.exists())

    def test_a_build_that_settles_nothing_is_a_failure(self):
        self.fill('req/' + self.K[0] + '.ctl', 8)
        with patch.object(self, 'tool', lambda w, a: setattr(w, 'last_out', '') or 0): self.assertIn('settled none of 1', self.watch(seed=False)); self.assertEqual(self.rc, W.TOOL_ERROR)


class Stopped(unittest.TestCase):
    def test_a_stopped_watcher_takes_its_tool_along(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t); py = d / 'env/venv/bin/python'; py.parent.mkdir(parents=True); (d / 'src/dm/gfx/tools').mkdir(parents=True); (d / 'root/req').mkdir(parents=True)
            (d / 'root/req' / ('1' * 16 + '.ctl')).touch(); py.write_text(f'#!/bin/sh\necho $$ > "{d}/pid"\nexec sleep 60\n'); py.chmod(0o755)
            p = subprocess.Popen([sys.executable, str(REPO / 'linux/appimage/layer_watch.py'), '--prepare', '--game', GAME, '--root', str(d / 'root'), '--src', str(d / 'src'), '--env',
                                  str(d / 'env'), '--log', str(d / 'log'), '--chain', CHAIN], env={**os.environ, 'NX_LAYER_MIN_MB': '1', 'NX_LAYER_STOP_MB': '1'})
            try:
                end = time.time() + 10
                while time.time() < end and not ((d / 'pid').exists() and (d / 'pid').read_text().strip()): time.sleep(0.05)
                tool = int((d / 'pid').read_text()); p.send_signal(signal.SIGTERM); p.wait(12)
            finally: p.kill(); p.wait()
            self.assertFalse(W.alive(tool)); self.assertIn('stopped (signal 15)', (d / 'log').read_text())


if __name__ == '__main__': unittest.main()
