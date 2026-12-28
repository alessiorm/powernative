#!/usr/bin/env python3
"""linux/appimage/launcher.py's game cards without PyQt6 or a display: a Quick pack (no shader library) is ready only while pack tools for this AppImage's shader version are there.
After an update to another shader version it offers Prepare again until they are. The real AppRun starts the same pack with a host that only writes down what it was given, and must agree
with the window: what it refuses to start has no Play button. Also: the settings Prepare gives the builder, one layer folder for all of them, and stopping a Prepare."""
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import time
import types
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
if sys.platform != 'linux': raise unittest.SkipTest('a Linux tool')   # (/proc, fcntl)
sys.path.insert(0, str(REPO / 'linux/appimage'))
GAME, OLD, NEW = '0400C3F00006E000', '0123456789ab', 'ba9876543210'
WRAPPER = 'dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate-linux'
READ = [f'dm/gfx/tools/{f}' for f in ('shader_seed.py', 'vk_android_build.py', 'dmsh_xlate_bin/dmsh_xlate.dll', 'dmsh_xlate_bin/Gommon.dll', 'dmsh_xlate_bin/dmsh_xlate.runtimeconfig.json', 'dmsh_xlate_bin/dmsh_xlate.deps.json')]
DEPS = '{"targets": {"net": {"x/1": {"runtime": {"dmsh_xlate.dll": {}, "lib/net9.0/Gommon.dll": {}}}}}}'
A, B = 'a' * 40, 'b' * 40   # the commits of two AppImages


class Widget:
    """stands in for every Qt class: keeps its text, takes any other call"""
    def __init__(self, text='', *_): self._text = text if isinstance(text, str) else ''
    def setText(self, t): self._text = t
    def text(self): return self._text
    def __getattr__(self, name):
        if name.startswith('__'): raise AttributeError(name)
        return Widget()   # (a method or a signal: both are called or asked for more)
    def __call__(self, *a, **k): return Widget()


class Anything(type):
    def __getattr__(cls, name): return Widget()


class Qt(Widget, metaclass=Anything): pass


def load(appdir, home, conf):
    qt = {n: types.ModuleType(n) for n in ('PyQt6', 'PyQt6.QtCore', 'PyQt6.QtGui', 'PyQt6.QtWidgets')}
    for m in qt.values(): m.__getattr__ = lambda name: Qt
    env = {'NX_APPDIR': str(appdir), 'NX_CONF': str(conf), 'HOME': str(home), 'XDG_DATA_HOME': str(home / 'data')}
    spec = importlib.util.spec_from_file_location('linux_launcher', REPO / 'linux/appimage/launcher.py')
    assert spec and spec.loader
    m = importlib.util.module_from_spec(spec)
    with patch.dict(sys.modules, qt), patch.dict(os.environ, env): spec.loader.exec_module(m)
    return m


class Cards(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix='nx test '); self.addCleanup(t.cleanup); self.home = Path(t.name)   # (a path with a space)
        self.app, self.conf, self.pe = self.home / 'app', self.home / 'cfg/banananative', self.home / 'data/banananative/packer'
        self.pack, self.nup = self.home / 'pack', self.home / f'Game [{GAME}].nup'
        for d in (self.app / 'usr/share/banananative', self.app / 'usr/bin', self.conf, self.pack, self.pe): d.mkdir(parents=True)
        self.nup.touch(); self.pack_tsv(); shutil.copy(REPO / 'linux/appimage/layer_watch.py', self.app / 'usr/share/banananative')
        host = self.app / f'usr/bin/nxhost_{GAME}'; host.write_text(f'#!/bin/sh\necho "$DM_VK_LAYER_DIR" > "{self.home}/started"\n'); host.chmod(0o755)
        p = patch.dict(os.environ); p.start(); self.addCleanup(p.stop)
        for k in [k for k in os.environ if k.startswith(('NX_', 'DM_'))] + ['DISPLAY', 'WAYLAND_DISPLAY', 'APPIMAGE']: os.environ.pop(k, None)
        val = self.home / 'bin/spirv-val'; val.parent.mkdir(); val.touch(0o755); os.environ['PATH'] = f'{val.parent}:/usr/bin:/bin'

    def pack_tsv(self, library=None):
        (self.pack / 'pack.tsv').write_text(f'title_id\t{GAME}\nname\tGame\n' + (f'shaders\tshaders/v-{library}/dmsh_vk.lib\n' if library else ''))

    def appimage(self, commit, chain):
        (self.app / 'usr/share/banananative/source').write_text(f'commit {commit}\nurl https://example.invalid\nversion 1\nchain {chain}\n')

    def tools(self, commit, chain, suffix=''):
        d = self.pe / f'src-{commit[:12]}{suffix}'
        for f, text in (('dm/gfx/tools/shader_layer.py', ''), ('dm/gfx/nvn/dmsh_chain_vk.h', f'#define DMSH_VK_CHAIN "{chain}"\n')):
            (d / f).parent.mkdir(parents=True, exist_ok=True); (d / f).write_text(text)
        for f in READ: (d / f).parent.mkdir(parents=True, exist_ok=True); (d / f).write_text(DEPS)
        for f in ('venv/bin/python', 'dotnet/dotnet', f'{d.name}/{WRAPPER}'):
            (self.pe / f).parent.mkdir(parents=True, exist_ok=True); (self.pe / f).touch(); (self.pe / f).chmod(0o755)
        return d

    def window(self): return load(self.app, self.home, self.conf)

    def card(self):
        """(the card's state, its buttons)"""
        m = load(self.app, self.home, self.conf); labels, buttons = [], []
        def label(t=''): w = Widget(t); labels.append(w); return w
        def button(t): buttons.append(t); return Widget(t)
        with patch.object(m, 'QLabel', label), patch.object(m, 'QPushButton', button), patch.object(m, 'pack_dirs', lambda: [str(self.pack)]), \
             patch.object(m, 'nup_files', lambda: [str(self.nup)]):
            m.Window.card(types.SimpleNamespace(busy=None, in_steam=[]), GAME, m.games()[GAME], True, m.SRC['chain'])
        self.details = labels[2].text(); self.layer = m.layer_dir(GAME, str(self.pack)); r = self.apprun()
        self.assertEqual('Play' in buttons, (self.home / 'started').exists(), r.stderr)
        self.said = r.stderr
        return labels[1].text(), buttons

    def apprun(self): return self.apprun_of(GAME)

    def apprun_of(self, game):
        """the real AppRun with this pack, as Steam starts it; the host it starts notes the layer folder it was given"""
        (self.home / 'started').unlink(missing_ok=True); shutil.rmtree(self.home / 'data/banananative' / game, ignore_errors=True)
        return subprocess.run(['sh', str(REPO / 'linux/appimage/AppRun'), str(self.pack), str(self.nup)], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30,
                              env={**os.environ, 'APPDIR': str(self.app), 'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'),
                                   'NX_GOVERNOR': '0', 'NX_LAYER_MIN_MB': str(1 << 30)})   # (no build starts: the watcher only ends with the host)

    def test_add_on_links_name_the_file_that_holds_the_add_on(self):
        """pack.tsv's aoc rows: the file the row names, beside the game file, when it is there; else the game's own. Links of an earlier run go"""
        self.appimage(A, OLD); self.tools(A, OLD)
        dlc, nsp = self.home / f'Game DLC [{GAME[:-4]}3001][v0].nup', self.home / 'Game: more.nsp'; dlc.touch(); nsp.touch(); aoc = self.home / 'data/banananative' / GAME / 'aoc'
        rows = {1: f'{dlc.name}:addon/{GAME[:-4]}3001/romfs', 2: f'{self.nup.name}:addon/{GAME[:-4]}3002/romfs', 3: f'Gone.nup:addon/{GAME[:-4]}3003/romfs', 4: f'{nsp.name}:addon/{GAME[:-4]}3004/romfs',
                5: 'dlc/5/romfs'}
        def links(): return {f.name: os.readlink(f) for f in aoc.iterdir()}
        with open(self.pack / 'pack.tsv', 'a') as f: f.write(''.join(f'aoc\t{n}\t{v}\n' for n, v in rows.items()))
        r = self.apprun(); self.assertTrue((self.home / 'started').exists(), r.stderr)
        self.assertEqual(links(), {'1.nup': str(dlc), '2.nup': str(self.nup), '3.nup': str(self.nup), '4.nsp': str(nsp), '5.nup': str(self.nup)})
        self.pack_tsv(); (aoc / '9.nx').symlink_to(nsp)
        with open(self.pack / 'pack.tsv', 'a') as f: f.write(f'aoc\t4\t{dlc.name}:addon/{GAME[:-4]}3004/romfs\n')
        subprocess.run(['sh', str(REPO / 'linux/appimage/AppRun'), str(self.pack), str(self.nup)], stdin=subprocess.DEVNULL, capture_output=True, timeout=30,
                       env={**os.environ, 'APPDIR': str(self.app), 'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'), 'NX_GOVERNOR': '0',
                            'NX_LAYER_MIN_MB': str(1 << 30)})
        self.assertEqual(links(), {'4.nup': str(dlc)})

    def test_add_on_links_leave_files_and_a_running_game_alone(self):
        """A file someone put in the add-on folder stays and its index gets no link; a start that finds the game running changes no link; a game file given
        by a relative path is linked by its full one"""
        import fcntl
        self.appimage(A, OLD); self.tools(A, OLD); dlc = self.home / 'Game DLC.nup'; dlc.touch(); aoc = self.home / 'data/banananative' / GAME / 'aoc'
        def rows(*r):
            self.pack_tsv()
            with open(self.pack / 'pack.tsv', 'a') as f: f.write(''.join(f'aoc\t{n}\t{v}:addon/{GAME[:-4]}300{n}/romfs\n' for n, v in r))
        def start(nup, cwd=None):
            (self.home / 'started').unlink(missing_ok=True)
            return subprocess.run(['sh', str(REPO / 'linux/appimage/AppRun'), str(self.pack), str(nup)], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30, cwd=cwd,
                                  env={**os.environ, 'APPDIR': str(self.app), 'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'),
                                       'NX_GOVERNOR': '0', 'NX_LAYER_MIN_MB': str(1 << 30)})
        def there(): return {f.name: os.readlink(f) if f.is_symlink() else f.read_text() for f in aoc.iterdir()}
        rows((1, dlc.name), (2, dlc.name), (3, dlc.name)); aoc.mkdir(parents=True)
        (aoc / '1.nx').write_text('mine'); (aoc / '2.nup').write_text('mine too'); (aoc / '3.nsp').symlink_to(self.nup)   # (a link of an earlier run is made again)
        r = start(self.nup); self.assertTrue((self.home / 'started').exists(), r.stderr)
        self.assertEqual(there(), {'1.nx': 'mine', '2.nup': 'mine too', '3.nup': str(dlc)})
        was = there(); rows((3, self.nup.name), (4, dlc.name))
        with open(aoc.parent / '.running', 'w') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX); r = start(self.nup)
            self.assertIn('already running', r.stderr); self.assertFalse((self.home / 'started').exists()); self.assertEqual(there(), was)
        r = start(self.nup); self.assertTrue((self.home / 'started').exists(), r.stderr)
        self.assertEqual(there(), {'1.nx': 'mine', '2.nup': 'mine too', '3.nup': str(self.nup), '4.nup': str(dlc)})
        (aoc / '1.nx').unlink(); (aoc / '2.nup').unlink(); rows((1, dlc.name), (2, 'Gone.nup'))
        r = start(self.nup.name, cwd=self.home); self.assertTrue((self.home / 'started').exists(), r.stderr)
        self.assertEqual(there(), {'1.nup': str(dlc), '2.nup': str(self.nup)})

    def ready(self):
        state, buttons = self.card()
        self.assertTrue(state.startswith('Ready to play'), state); self.assertIn('Play', buttons)

    def again(self):
        state, buttons = self.card()
        self.assertTrue(state.startswith('Needs preparing again'), state); self.assertIn('Prepare again', buttons); self.assertNotIn('Play', buttons)

    def test_an_update_to_another_shader_version(self):
        self.appimage(A, OLD); self.tools(A, OLD); self.ready()
        self.appimage(B, NEW); self.again()   # the old AppImage's tools build the old version's shaders
        self.tools(B, NEW); self.ready()      # Prepare again downloaded the new ones

    def test_an_update_with_the_same_shader_version(self):
        self.tools(A, OLD); self.appimage(B, OLD); self.ready()

    def test_an_unfinished_download_is_no_builder(self):
        self.tools(A, OLD); self.tools(B, NEW, '.part'); self.appimage(B, NEW); self.again()

    def test_tools_that_are_not_complete(self):
        self.appimage(A, OLD); self.again()   # never downloaded
        for gone in ('venv', 'dotnet', f'src-{A[:12]}/dm/gfx/tools', *(f'src-{A[:12]}/{f}' for f in (WRAPPER, *READ))):
            with self.subTest(gone=gone): self.tools(A, OLD); self.ready(); p = self.pe / gone; shutil.rmtree(p) if p.is_dir() else p.unlink(); self.again()
        wrapper = self.tools(A, OLD) / WRAPPER; self.ready(); wrapper.chmod(0o644); self.again()
        self.tools(A, OLD); real = shutil.which
        for gone in ('spirv-val', 'nice', 'ionice'):
            with self.subTest(gone=gone), patch.object(shutil, 'which', lambda t, gone=gone, **k: None if t == gone else real(t, **k)): self.assertIsNone(self.window().layer_watch.builder_src(str(self.pe), A, OLD))

    def test_another_commits_tools_without_the_translator(self):
        self.tools(A, OLD); (self.pe / f'src-{A[:12]}' / WRAPPER).unlink(); self.appimage(B, OLD); self.again(); self.tools(A, OLD); self.ready()

    def test_a_pack_with_its_shaders_needs_no_builder(self):
        self.pack_tsv(library=OLD); self.appimage(A, OLD); self.ready()
        os.environ['NX_LAYER'] = '0'; self.ready(); del os.environ['NX_LAYER']
        os.environ['NX_LAYER_MAX_MB'] = '0'; self.ready(); del os.environ['NX_LAYER_MAX_MB']

    def test_settings_that_leave_the_shaders_unbuilt(self):
        self.appimage(A, OLD); self.tools(A, OLD); self.ready()
        for line in ('NX_LAYER=0', 'DM_VK_LAYER=0', 'NX_LAYER_MAX_MB=0'):
            for f in (f'{GAME}.env', 'settings.env'):
                with self.subTest(line=line, f=f):
                    (self.conf / f).write_text(line + '\n'); state, buttons = self.card(); (self.conf / f).unlink()
                    self.assertTrue(state.startswith('Needs its shaders'), state); self.assertEqual(buttons[0], 'Build all shaders'); self.assertIn('choose Build all shaders', self.said)
        (self.conf / 'settings.env').write_bytes(b'NX_LAYER=0\r\n'); self.assertTrue(self.card()[0].startswith('Needs its shaders'))   # (a file saved on Windows)
        (self.conf / 'settings.env').write_text('NX_LAYER_MAX_MB=0\n'); (self.conf / f'{GAME}.env').write_text('NX_LAYER_MAX_MB=100\n'); self.ready()   # (the game's file wins)

    def test_a_zero_limit_with_shaders_built_before(self):
        self.appimage(A, OLD); self.tools(A, OLD); own = self.home / 'own layer'; os.environ.update(DM_VK_LAYER_DIR=str(own), NX_LAYER_MAX_MB='0')
        (own / f'lib/v-{OLD}').mkdir(parents=True); (own / f'lib/v-{OLD}/dmsh_vk.lib').touch(); self.ready(); self.assertIn('no more shaders are built', self.card()[0])

    def test_one_layer_folder_for_the_host_the_builder_and_the_window(self):
        self.appimage(A, OLD); self.tools(A, OLD); own = self.home / 'own layer'
        def same(folder): self.ready(); self.assertEqual((self.layer, (self.home / 'started').read_text().strip()), (str(folder), str(folder)))
        same(self.home / 'data/banananative' / GAME / 'temp/shader_layer')
        (self.conf / f'{GAME}.env').write_text(f'DM_VK_LAYER_DIR={own}/\n'); same(own)
        log, end = self.home / 'data/banananative/launcher.log', time.time() + 10
        while time.time() < end and f'folder {own})' not in log.read_text(): time.sleep(0.05)
        self.assertIn(f'folder {own})', log.read_text())   # the watcher AppRun started
        (own / 'req').mkdir(); (own / 'req' / ('1' * 16 + '.ctl')).touch(); self.card(); self.assertIn('1 waiting', self.details)
        (self.conf / f'{GAME}.env').write_text('DM_VK_LAYER_DIR=in-pack\n'); same(self.pack / 'in-pack')
        os.environ['DM_VK_LAYER_DIR'] = str(self.home / 'exported'); same(self.home / 'exported')

    def test_a_consoles_settings_file_sits_between_the_games_and_every_games(self):
        """switch2.env for a Switch 2 title (0400…), switch.env for every other: read after <title ID>.env and before settings.env, by AppRun and by the game
        window alike; the other console's file is not read, and without the file nothing changes"""
        self.appimage(A, OLD); keys = ('NX_T_EVERY', 'NX_T_CONSOLE', 'NX_T_GAME', 'NX_T_ENV', 'DM_VK_LAYER_DIR'); os.environ['NX_T_ENV'] = 'env'
        def lines(who, first): return ''.join(f'{k}={who}\n' for k in keys[first:4]) + (f'DM_VK_LAYER_DIR={who} layer\n' if who != 'every' else '')   # (a relative one: under the pack)
        for game, own, other in ((GAME, 'switch2.env', 'switch.env'), ('0100152000022000', 'switch.env', 'switch2.env')):
            (self.pack / 'pack.tsv').write_text(f'title_id\t{game}\nname\tGame\nshaders\tshaders/v-{OLD}/dmsh_vk.lib\n'); host = self.app / f'usr/bin/nxhost_{game}'
            host.write_text('#!/bin/sh\nprintf "%s\\n" ' + ' '.join(f'"${k}"' for k in keys) + f' > "{self.home}/started"\n'); host.chmod(0o755)
            (self.conf / 'settings.env').write_text(lines('every', 0)); (self.conf / other).write_text(lines('other', 0)); (self.conf / f'{game}.env').write_text(''.join(f'{k}=game\n' for k in keys[2:4]))
            for console, want in ((True, ['every', 'console', 'game', 'env', f'{self.pack}/console layer']),
                                  (False, ['every', 'every', 'game', 'env', f'{self.home}/data/banananative/{game}/temp/shader_layer'])):
                with self.subTest(game=game, console=console):
                    if console: (self.conf / own).write_text(lines('console', 1))
                    else: (self.conf / own).unlink()
                    r = self.apprun_of(game); self.assertEqual((self.home / 'started').read_text().splitlines(), want, r.stderr)
                    m = self.window(); s = m.settings(game); self.assertEqual([s[k] for k in keys[:4]] + [m.layer_dir(game, str(self.pack))], want)

    def test_the_ram_saver_is_off_only_with_memory_and_zram(self):
        self.pack_tsv(OLD); self.appimage(A, OLD); awk = self.home / 'bin/awk'   # (AppRun's reads of /proc, from files here)
        awk.write_text(f'#!/bin/sh\nfor a; do shift; case "$a" in /proc/meminfo|/proc/swaps) a="{self.home}/${{a#/proc/}}" ;; esac; set -- "$@" "$a"; done; exec {shutil.which("awk")} "$@"\n'); awk.chmod(0o755)
        host = self.app / f'usr/bin/nxhost_{GAME}'; host.write_text(f'#!/bin/sh\necho "$DM_MEM_FILEBACK" > "{self.home}/started"\n'); G, page = 1 << 20, os.sysconf('SC_PAGESIZE') // 1024
        big, zram = int(10.9 * G), ('/dev/zram0', 11 * G - page)   # (/proc/swaps: a device's size less the page of its swap header)
        for mem, swaps, conf, env, value in ((big, [zram], '', None, '0'), (big, [('/dev/zram0', 4 * G - page)], '', None, '0'), (big, [('/dev/zram0', 2 * G - page), ('/dev/zram1', 2 * G - page)], '', None, '0'),
                                             (big, [('/dev/zram0', 4 * G - 2 * page)], '', None, '1'), (big, [], '', None, '1'), (big, [('/dev/zram0', 3 * G - page)], '', None, '1'),
                                             (big, [('/home/zram.swap', 16 * G)], '', None, '1'), (int(7.4 * G), [zram], '', None, '1'), (big, [zram], 'DM_MEM_FILEBACK=1\n', None, '1'),
                                             (big, [zram], '', '1', '1'), (big, [], 'DM_MEM_FILEBACK=0\n', None, '0'), (big, [], 'DM_MEM_FILEBACK=1\n', '0', '0')):
            with self.subTest(mem=mem, swaps=swaps, conf=conf, env=env):
                (self.home / 'meminfo').write_text(f'MemTotal:       {mem} kB\nSwapTotal:      {sum(k for _, k in swaps)} kB\n')
                (self.home / 'swaps').write_text('Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n' + ''.join(f'{n}                              partition\t{k}\t\t0\t\t100\n' for n, k in swaps))
                (self.conf / f'{GAME}.env').write_text(conf); os.environ.pop('DM_MEM_FILEBACK', None)
                if env: os.environ['DM_MEM_FILEBACK'] = env
                r = self.apprun(); self.assertEqual((self.home / 'started').read_text().strip(), value, r.stderr)

    def test_a_start_waits_for_every_saved_shader_unless_set(self):
        self.pack_tsv(OLD); self.appimage(A, OLD); host = self.app / f'usr/bin/nxhost_{GAME}'
        host.write_text(f'#!/bin/sh\necho "${{DM_VK_PREPARE_MAX_S-unset}} ${{DM_VK_PREPARE_SLOTS-unset}}" > "{self.home}/started"\n')
        for every, game, env, value in (('', '', None, '0'), ('DM_VK_PREPARE_MAX_S=5\n', '', None, '5'), ('DM_VK_PREPARE_MAX_S=5\n', 'DM_VK_PREPARE_MAX_S=20\n', None, '20'),
                                        ('DM_VK_PREPARE_MAX_S=5\n', '', '60', '60'), ('#DM_VK_PREPARE_MAX_S=5\n', '', None, '0')):
            with self.subTest(every=every, game=game, env=env):
                (self.conf / 'settings.env').write_text(every); (self.conf / f'{GAME}.env').write_text(game); os.environ.pop('DM_VK_PREPARE_MAX_S', None)
                if env: os.environ['DM_VK_PREPARE_MAX_S'] = env
                r = self.apprun(); self.assertEqual((self.home / 'started').read_text().split(), [value, 'unset'], r.stderr)   # (compiles at once: the host's own number)

    def test_a_failed_build_is_on_the_card(self):
        self.appimage(A, OLD); self.tools(A, OLD); own = self.home / 'own'; own.mkdir(); os.environ['DM_VK_LAYER_DIR'] = str(own)
        (own / f'.failed-{OLD}').write_text('a build ended with exit 1: <x>\n'); self.ready(); self.assertIn('exit 1: &lt;x&gt;', self.details)

    def prepare(self, tool):
        """a Quick Prepare's script, with the given stand-in for layer_watch.py → (the window, the script's output)"""
        src = self.tools(A, OLD); (src / 'linux/tools').mkdir(parents=True, exist_ok=True); p = src / 'linux/tools/linux-pack.sh'
        p.write_text('#!/bin/sh\nwhile [ "$1" != --out ]; do shift; done; last=$2; mkdir -p "$last"; printf "romfs\\tbase:update/1/romfs\\n" > "$last/pack.tsv"\n'); p.chmod(0o755)
        (src / 'dm/games' / GAME).mkdir(parents=True, exist_ok=True); (src / 'dm/games' / GAME / 'shader_first.tsv').touch()
        (self.app / 'usr/share/banananative/layer_watch.py').write_text(tool); m = load(self.app, self.home, self.conf); got = []
        w = types.SimpleNamespace(src=str(src), out=str(self.home / 'out'), full=False, busy=GAME, nup=str(self.nup), log=str(self.home / 'log'), stage=None, bar=Widget(), step=Widget(), pack_done=None,
                                  start=lambda script, done: got.append(script), failed=self.fail)
        w.end_stage = lambda: m.Window.end_stage(w); m.Window.run_pack(w); return m, w, got[0]

    def test_prepare_gives_the_builder_the_settings_in_force(self):
        self.appimage(A, OLD)
        (self.conf / 'settings.env').write_text('NX_LAYER_MIN_MB=1\nNX_LAYER_STOP_MB=2\nNX_LAYER_MAX_MB=3\nDM_VK_LAYER_DIR=/every\n')
        (self.conf / f'{GAME}.env').write_text(f'NX_LAYER_STOP_MB=20\nNX_LAYER_MAX_MB=30\nDM_VK_LAYER_DIR={self.home}/it\'s mine\n'); os.environ['NX_LAYER_MAX_MB'] = '300'
        _, _, script = self.prepare("import os, sys\nprint(*(os.environ['NX_LAYER_' + k + '_MB'] for k in ('MIN', 'STOP', 'MAX')), sys.argv[sys.argv.index('--root') + 1], sep='|')\n")
        r = subprocess.run(['sh', '-c', script], capture_output=True, text=True); self.assertIn(f"1|20|300|{self.home}/it's mine\n", r.stdout, r.stderr)

    def test_the_packer_is_given_the_commit_of_its_source(self):
        self.appimage(A, OLD); _, _, script = self.prepare('')
        tool = self.pe / f'src-{A[:12]}/linux/tools/linux-pack.sh'; tool.parent.mkdir(parents=True, exist_ok=True); tool.write_text('#!/bin/sh\necho "packer $DM_PACKER_COMMIT"; exit 1\n'); tool.chmod(0o755)
        self.assertIn(f'packer {A[:12]}\n', subprocess.run(['sh', '-c', script], capture_output=True, text=True).stdout)

    def whole_prepare(self, m):
        """Window.prepare to its end, through the real script with stand-in tools → what the window said"""
        said = []; box = types.SimpleNamespace(warning=lambda *a: said.append(a[2]), StandardButton=types.SimpleNamespace(Yes=1))
        w = types.SimpleNamespace(refresh=lambda: None, step=Widget(), bar=Widget(), proc=None); os.environ['NX_LAUNCHER_YES'] = '1'
        for n in ('run_pack', 'end_stage', 'failed', 'pack_done'): setattr(w, n, lambda *a, n=n: getattr(m.Window, n)(w, *a))
        def start(script, done): r = subprocess.run(['sh', '-c', script], capture_output=True); w.logf = open(os.devnull, 'w'); done(r.returncode == 0)
        w.start = start; run = subprocess.run
        def no_game(a, **k): return types.SimpleNamespace(returncode=1) if a[0] == 'pgrep' else run(a, **k)
        with patch.object(m, 'QMessageBox', box), patch.object(m, 'SELF', 'true'), patch.object(m.subprocess, 'run', no_game), patch('builtins.print') as p:
            m.Window.prepare(w, str(self.nup), full=True); return said + [c.args[0] for c in p.call_args_list]

    def linked(self):
        """a pack folder that is a link to <home>/sd/pk, among other people's files"""
        self.appimage(A, OLD); m, _, _ = self.prepare(''); sd = self.home / 'sd'; pk = sd / 'pk'; pk.mkdir(parents=True)
        Path(m.PACKS).mkdir(parents=True, exist_ok=True); link = Path(m.PACKS) / GAME; link.symlink_to(pk)
        for n in ('pk.new', 'pk.old', f'{GAME}.new', f'.{GAME}-prepare-mine', f'{GAME}-work'): (sd / n).mkdir(); (sd / n / 'photo').write_text(n)
        (pk / 'pack.tsv').write_text(f'title_id\t{GAME}\nname\tOld\n'); (pk / 'holiday.jpg').touch()
        return m, sd, pk, link

    def tree(self, d): return {str(p.relative_to(d)): p.read_text() if p.is_file() else None for p in sorted(d.rglob('*'))}

    def test_other_files_survive_a_prepare_over_a_linked_pack(self):
        m, sd, pk, link = self.linked(); was = self.tree(sd)
        (Path(m.PACKS) / f'{GAME}.old').mkdir()
        for _ in range(2):
            said = self.whole_prepare(m); self.assertTrue(said[-1].startswith('prepared:'), said); self.assertEqual(self.tree(sd), was)
            self.assertFalse(link.is_symlink()); self.assertEqual([p.name for p in link.iterdir()], ['pack.tsv']); self.assertEqual(sorted(p.name for p in Path(m.PACKS).iterdir()), [GAME, f'{GAME}.old'])

    def test_a_swap_that_fails_keeps_the_old_pack(self):
        m, _, _, link = self.linked(); link.unlink(); link.mkdir(); (link / 'pack.tsv').write_text('old'); n, rename = [], os.rename
        def broken(a, b):
            n.append(a)
            if len(n) > 1: raise OSError(5, 'broken')
            rename(a, b)
        with patch.object(m.pack_swap.os, 'rename', broken): said = self.whole_prepare(m)
        old = Path(said[-1].split('The old pack is in ')[1].rstrip('.')); self.assertEqual((old / 'pack.tsv').read_text(), 'old')
        said = self.whole_prepare(m); self.assertTrue(said[-1].startswith('prepared:')); self.assertEqual([p.name for p in Path(m.PACKS).iterdir()], [GAME])

    def test_prepare_passes_a_failure_on(self):
        self.appimage(A, OLD)
        for code, line in ((0, ''), (75, 'stage: the first shaders were not built now'), (1, 'starter shaders failed')):
            with self.subTest(code=code):
                out = subprocess.run(['sh', '-c', self.prepare(f'import sys; sys.exit({code})')[2]], capture_output=True, text=True); self.assertEqual(out.returncode, 0)
                self.assertIn(line, out.stdout); self.assertEqual('failed' in out.stdout, code == 1)

    def test_stop_and_close_end_everything_a_prepare_started(self):
        """a tool in a session of its own (as layer_watch.py and the packer start theirs), under a shell: gone when stop and closeEvent return, and the lock is free"""
        self.appimage(A, OLD); m = load(self.app, self.home, self.conf); box = types.SimpleNamespace(StandardButton=types.SimpleNamespace(Yes=1), question=lambda *a: 1)
        tool = self.home / 'tool.py'
        tool.write_text("import fcntl, os, signal, subprocess, sys, time\nl = open(sys.argv[1] + '/lock', 'w'); fcntl.flock(l, fcntl.LOCK_EX)\n"
                        "c = subprocess.Popen(['sleep', '60'], start_new_session=True)\nopen(sys.argv[1] + '/pid', 'w').write(str(c.pid))\n"
                        "def end(*a): time.sleep(0.5); c.terminate(); c.wait(); os._exit(0)\nsignal.signal(signal.SIGTERM, end)\nwhile True: time.sleep(1)\n")
        for how in ('stop', 'closeEvent'):
            with self.subTest(how=how):
                (self.home / 'pid').unlink(missing_ok=True); stage, lock = m.pack_swap.make(str(self.home / 'out'))
                p = subprocess.Popen(['setsid', '-w', 'sh', '-c', f'"{sys.executable}" "{tool}" "{self.home}"; true'])
                end = time.time() + 10
                while time.time() < end and not ((self.home / 'pid').exists() and (self.home / 'pid').read_text()): time.sleep(0.02)
                child = int((self.home / 'pid').read_text())
                def wait(ms, p=p):
                    try: p.wait(ms / 1000)
                    except subprocess.TimeoutExpired: pass
                w = types.SimpleNamespace(out=str(self.home / 'out'), busy=GAME, refresh=lambda: None, starter=True, stage=stage, stage_lock=lock, proc=types.SimpleNamespace(finished=Widget(), processId=lambda p=p: p.pid, waitForFinished=wait))
                w.stop_now = lambda w=w: m.Window.stop_now(w); w.end_stage = lambda w=w: m.Window.end_stage(w)
                with patch.object(m, 'QMessageBox', box): getattr(m.Window, how)(*([w] if how == 'stop' else [w, Widget()]))
                self.assertIsNone(w.proc); self.assertFalse(m.groups_alive({child, p.pid})); self.assertFalse(Path(stage).exists())
                with open(self.home / 'lock', 'w') as f:
                    import fcntl
                    fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)

    def test_stop_waits_long_only_for_the_first_shaders(self):
        self.appimage(A, OLD); m = load(self.app, self.home, self.conf)
        p = subprocess.Popen(['setsid', '-w', 'sh', '-c', f'trap "" TERM; echo > "{self.home}/up"; while :; do sleep 0.1; done'])
        while not (self.home / 'up').exists(): time.sleep(0.02)
        w = types.SimpleNamespace(out=str(self.home / 'out'), starter=False, end_stage=lambda: None, proc=types.SimpleNamespace(finished=Widget(), processId=lambda: p.pid, waitForFinished=lambda ms: p.poll()))
        t = time.monotonic(); m.Window.stop_now(w); self.assertLess(time.monotonic() - t, 5); p.wait(5); self.assertFalse(m.groups_alive({p.pid}))

    def test_a_library_of_an_older_version(self):
        self.pack_tsv(library=OLD); self.appimage(B, NEW); m = load(self.app, self.home, self.conf)
        self.assertFalse(m.kept_library(GAME, {'pack': str(self.pack), 'shaders': 'x'}, NEW))


if __name__ == '__main__': unittest.main()
