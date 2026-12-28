#!/usr/bin/env python3
"""linux/appimage/pack_swap.py: a new pack takes the old one's place, and no other file is ever lost, whichever rename fails and wherever a Prepare is killed. Then AppRun's zenity
Prepare, the real script with stand-in tools (launcher.py's is in test_linux_launcher.py)."""
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
if sys.platform != 'linux': raise unittest.SkipTest('a Linux tool')   # (/proc, fcntl)
sys.path.insert(0, str(REPO / 'linux/appimage'))
import pack_swap as P   # noqa: E402

GAME = '0400C3F00006E000'
TSV = f'title_id\t{GAME}\nname\t%s\n'
OTHER = '010015100B514000'
TOOLS = {'venv/bin/python': '', 'dotnet/dotnet': '', 'SRC/linux/tools/linux-pack.sh': '', 'SRC/dm/gfx/tools/shader_layer.py': '', 'SRC/dm/gfx/tools/shader_seed.py': '',
         'SRC/dm/gfx/tools/vk_android_build.py': '', 'SRC/dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate.deps.json': '{"targets": {}}', 'SRC/dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate.runtimeconfig.json': ''}


class Killed(BaseException): pass


def put(d, files):
    for f, t in files.items(): (d / f).parent.mkdir(parents=True, exist_ok=True); (d / f).write_text(t)


def texts(d): return [p.read_text() for p in d.rglob('*') if p.is_file() and not p.is_symlink()]


def tree(d): return {str(p.relative_to(d)): p.read_text() if p.is_file() else None for p in d.rglob('*')}


class Swap(unittest.TestCase):
    MINE = {'layer/lib/built': 'layer', 'media/layer/built': 'deep layer', 'media/holiday.jpg': 'photo', f'Game [{GAME}].nup': 'the game', 'shaders/own/built': 'layer in shaders',   # (not the packer's)
            'backup/pack.tsv': 'a copy', 'backup/main.android.key': 'of a pack', '1.7.0/pack.tsv': 'another', '1.7.0/main.patched.bin': 'version', '1.7.0/save.zip': 'a save',
            '43/notes.txt': 'notes', 'p1/shaders/photo': 'in a program', 'shaders/holiday.jpg': 'in shaders', 'cheats/mine.txt': 'a list', 'cheats/FEDCBA9876543210.txt': 'my cheats', 'p7/pack.tsv': 'my copy', 'bcat/mine': 'in bcat', 'bcat/x/mine': 'deeper in bcat',
            'p1/cheats/0123456789ABCDEF.txt': 'cheats in a program'}
    THEIRS = {'pack.tsv': TSV % 'Old', 'game.tsv': 'variant\t43\tmain\t4:3\ncheats\tcheats/0123456789ABCDEF.txt\nprograms\t1=0400000000000001 2=0400000000000002\nbcat_seed\ta=x/y b=z\nue_ui_layout\ta\tb\tc\nscene_scale_palette\ta\tb\t1\n', 'main.patched.bin': 'old code', 'main.match.tsv': 'old', 'main.android.key.tmp': 'old', 'nro.tsv.partial': 'old', 'nro0.fixups.tsv': 'old',
              'rewrite_main.log': 'old', 'shaders/v-1/dmsh_vk.lib': 'old library', 'shaders/v-1/inputs.tsv': 'old', 'p1/pack.tsv': 'old', 'p1/main.patched.bin': 'old', '43/main.android.key': 'old',
              'cheats/0123456789ABCDEF.txt': 'old', 'bcat/x/y': 'old', 'bcat/x/y.partial': 'old', 'bcat/z': 'old', 'ue_ui/a/b.pak': 'old', 'scene_res/1080/c': 'old', '.nup-src/main/main': 'old', '.rewrite-main/x': 'old'}

    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix='nx test '); self.addCleanup(t.cleanup); self.home = Path(t.name); self.packs = self.home / 'packs'; self.out = self.packs / GAME; self.n = 0

    def old(self, d=None):
        put(d or self.out, {**self.THEIRS, **self.MINE})

    def new(self, lay=''):
        stage, lock = P.make(str(self.out), lay); put(Path(stage, 'pack'), {'pack.tsv': TSV % 'New', 'shaders/v-2/dmsh_vk.lib': 'new library'}); return stage, lock

    def prepare(self, lay=''):
        stage, lock = self.new(lay)
        try: P.swap(str(self.out), stage, lay)
        finally: gone = P.drop(stage); lock.close()
        return gone

    def left(self): return sorted(p.name for p in self.packs.iterdir())

    def test_only_the_packers_files_are_replaced(self):
        self.old(); lay = str(self.out / 'shaders/own')
        for _ in range(2): self.assertTrue(self.prepare(lay))
        self.assertEqual({k: v for k, v in tree(self.out).items() if v is not None}, {'pack.tsv': TSV % 'New', 'shaders/v-2/dmsh_vk.lib': 'new library', **self.MINE}); self.assertEqual(self.left(), [GAME])

    def test_nothing_beside_the_pack_is_touched(self):
        self.old(); put(self.packs, {f'{GAME}{x}/mine': x for x in ('.new', '.old', '-work')}); put(self.packs, {f'.{GAME}-prepare-mine/mine': '', f'.{GAME}-prepare-x/lock': '', f'.{GAME}-prepare-x/mine': ''})
        others = {k: v for k, v in tree(self.packs).items() if not k.startswith(GAME + '/') and k != GAME}
        self.prepare(); self.assertEqual({k: v for k, v in tree(self.packs).items() if not k.startswith(GAME + '/') and k != GAME}, others)

    def test_the_folder_a_link_leads_to_is_not_changed(self):
        sd = self.home / 'sd'; self.old(sd / 'pk'); put(sd, {'pk.new/mine': 'a', 'pk.old/mine': 'b'}); (sd / 'chain').symlink_to('pk'); was = tree(sd); self.packs.mkdir()
        for to in (sd / 'pk', '../sd/pk', '../sd/chain'):
            with self.subTest(to=to):
                self.out.symlink_to(to); lay = str(self.out / 'layer'); self.assertTrue(self.prepare(lay)); self.assertFalse(self.out.is_symlink())
                self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % 'New'); self.assertEqual((self.out / 'layer/lib/built').read_text(), 'layer')   # (used where it is)
                self.assertTrue(self.prepare(lay)); self.assertTrue((self.out / 'layer').is_symlink()); self.assertEqual(tree(sd), was); P.shutil.rmtree(self.out)
        self.out.symlink_to(self.home / 'unplugged'); self.assertTrue(self.prepare()); self.assertTrue((self.out / 'pack.tsv').exists())

    def test_links_in_the_pack(self):
        put(self.home / 'sd', {'layer/built': 'x', 'shaders/lib': 'y'}); was = tree(self.home / 'sd'); put(self.out, {'pack.tsv': TSV % 'Old'})
        (self.out / 'layer').symlink_to('../../sd/layer'); (self.out / 'shaders').symlink_to(self.home / 'sd/shaders'); (self.home / 'way').symlink_to(self.packs)
        for _ in range(2): self.prepare(str(self.home / 'way' / GAME / 'layer')); self.assertEqual((self.out / 'layer/built').read_text(), 'x')
        self.assertTrue((self.out / 'layer').is_symlink()); self.assertEqual(tree(self.home / 'sd'), was)

    def broken(self, at, how, lasting):
        """os.rename that breaks at the at-th call: 'fails' (an error, also every later one when lasting) or 'before'/'after' (killed before/after it)"""
        rename = os.rename; self.n = 0
        def f(a, b):
            self.n += 1
            if how == 'fails' and (self.n == at or (lasting and self.n > at)): raise OSError(5, 'broken')
            if how == 'before' and self.n == at: raise Killed
            rename(a, b)
            if how == 'after' and self.n == at: raise Killed
        return patch.object(P.os, 'rename', f)

    def test_no_file_is_lost_wherever_it_breaks(self):
        lay = str(self.out / 'shaders/own'); sd = self.home / 'sd/pk'
        for linked in (False, True):
            for how, lasting in (('fails', False), ('fails', True), ('before', False), ('after', False)):
                at = 0
                while True:
                    at += 1
                    with self.subTest(linked=linked, how=how, lasting=lasting, at=at):
                        P.shutil.rmtree(self.packs, ignore_errors=True); self.packs.mkdir()
                        if linked: P.shutil.rmtree(sd, ignore_errors=True); self.old(sd); self.out.symlink_to('../sd/pk')
                        else: self.old()
                        stage, lock = self.new(lay); whole = True
                        with self.broken(at, how, lasting):
                            try: P.swap(str(self.out), stage, lay)
                            except (OSError, Killed) as e:
                                whole = False
                                if isinstance(e, OSError): P.drop(stage)   # (as Prepare does; a killed one does nothing more)
                                if isinstance(e, OSError) and not lasting: self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % 'Old'); self.assertEqual(self.left(), [GAME])
                                if 'The old pack is in' in str(e): self.assertTrue(os.path.lexists(str(e).rsplit('The old pack is in ', 1)[1]))
                        lock.close(); found = texts(self.home)
                        for t in [*self.MINE.values(), *([] if whole else ['old code'] if self.n < 3 else [])]: self.assertIn(t, found)
                        self.assertTrue(self.prepare(lay)); self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % 'New')   # the next Prepare puts everything right
                        self.assertEqual(self.left(), [GAME])
                        if linked: self.assertEqual((sd / 'main.patched.bin').read_text(), 'old code'); self.assertEqual((self.out / 'shaders/own/built').read_text(), 'layer in shaders')
                        else: self.assertEqual({k: v for k, v in tree(self.out).items() if v in self.MINE.values()}, self.MINE)
                    if whole: break
                self.assertGreater(at, 3)

    def test_the_pack_folder_comes_back_in_the_middle(self):
        self.old(); stage, lock = self.new(); rename = os.rename
        def race(a, b):
            rename(a, b)
            if a == str(self.out): put(self.out, {'layer/req/new': 'request'})   # (a game started meanwhile)
        with patch.object(P.os, 'rename', race), self.assertRaises(OSError) as e: P.swap(str(self.out), stage)
        self.assertIn(f'{stage}/old', str(e.exception)); self.assertFalse(P.drop(stage)); lock.close(); P.clear(str(self.out)); self.assertIn('old code', texts(self.packs)); self.assertIn('request', texts(self.packs))

    def test_what_could_not_be_deleted_is_deleted_next_time(self):
        stage, lock = self.new(); lock.close(); d = Path(stage, 'pack/shaders'); d.chmod(0o500)
        if os.access(d, os.W_OK): self.skipTest('root')
        P.drop(stage); self.assertTrue(Path(stage, 'lock').exists()); d.chmod(0o700); P.clear(str(self.out)); self.assertEqual(self.left(), [])

    def test_the_names_the_packer_writes(self):
        rewriter = (REPO / 'dm/tools/patch_nso.py').read_text(encoding='utf-8'); packer = (REPO / 'scripts/pack_android.py').read_text(encoding='utf-8')
        names = {'main.' + n for n in re.findall(r"open\(P\('([\w.]+)'\)", rewriter)} | {'main.' + n for n in re.findall(r"NAME \+ '\.([\w.]+)'", rewriter)}
        names |= {re.sub(r'\{[^}]+\}', '0', n) for n in re.findall(r"out\)? / f?'([^']+\.[^']+)'", packer)}
        self.assertLessEqual({'main.patched.bin', 'main.obs.tsv', 'main.match.tsv', 'pack.tsv.partial', 'nro.tsv.partial', 'rewrite_0.log'}, names)
        for n in names - {'0.0'}: self.assertTrue(P.OURS.fullmatch(n), n)   # ({name}.{ext})

    def test_folders_the_game_has_no_row_for(self):
        mine = {f: f for f in ('cheats/0123456789ABCDEF.txt', 'p1/pack.tsv', 'p1/main.patched.bin', '43/main.android.key', 'bcat/a', 'ue_ui/a', 'scene_res/a')}
        for game in ({}, {'game.tsv': 'name\tGame\n'}):
            with self.subTest(game=game): put(self.out, {'pack.tsv': TSV % 'Old', **game, **mine}); self.prepare(); self.assertEqual({k: v for k, v in tree(self.out).items() if v in mine}, mine); P.shutil.rmtree(self.out)

    def test_a_layer_folder_anywhere_in_the_pack(self):
        for lay in ('.', 'shaders', '43', 'p1', 'shaders/v-1/layer', 'bcat/layer', '43/layer', 'p1/a/b'):
            with self.subTest(lay=lay):
                self.old(); put(self.out / lay, {'lib/built': 'x', 'req/1.ctl': 'y'})
                for _ in range(2): self.prepare(str(self.out / lay)); self.assertEqual([(self.out / lay / f).read_text() for f in ('lib/built', 'req/1.ctl')], ['x', 'y'])
                self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % 'New'); self.assertNotIn('old code', texts(self.packs)); P.shutil.rmtree(self.out)

    def test_names_the_new_pack_has_already(self):
        self.old(); put(self.out, {'mods/a': 'old a', 'mods/both': 'old both'}); stage, lock = self.new()
        with self.broken(2, 'after', False), self.assertRaises(Killed): P.swap(str(self.out), stage)
        lock.close(); put(self.out, {'mods/b': 'new b', 'mods/both': 'new both'}); self.prepare()
        self.assertEqual(tree(self.out / 'mods'), {'a': 'old a', 'b': 'new b', 'both': 'new both', 'both.1': 'old both'})

    def test_a_running_prepare_is_left_alone(self):
        stage, lock = self.new(); P.clear(str(self.out)); self.assertTrue(Path(stage, 'pack/pack.tsv').exists()); lock.close(); P.clear(str(self.out)); self.assertEqual(self.left(), [])


class AppRun(unittest.TestCase):
    """AppRun's own Prepare, for systems without PyQt6"""
    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix='nx test '); self.addCleanup(t.cleanup); h = self.home = Path(t.name); self.packs = h / 'Games/BananaNative/packs'; self.out = self.packs / GAME
        share = h / 'app/usr/share/banananative'; share.mkdir(parents=True); self.packs.mkdir(parents=True); src = 'src-' + 'a' * 12
        for f in ('layer_watch.py', 'pack_swap.py', 'pack_run.py'): (share / f).write_bytes((REPO / 'linux/appimage' / f).read_bytes())
        (share / 'source').write_text(f'commit {"a" * 40}\nurl https://example.invalid\nchain x\n'); put(h / 'data/banananative/packer', {k.replace('SRC', src): v for k, v in TOOLS.items()})
        put(h, {f'Games/Game [{GAME}].nup': '', f'app/usr/bin/nxhost_{GAME}': '#!/bin/sh\n', 'bin/spirv-val': '', 'bin/pgrep': '#!/bin/sh\nexit 1\n', 'bin/update-desktop-database': '', 'bin/zenity': '''#!/bin/sh
case "$*" in *--file-selection*) ls "$HOME"/Games/*.nup ;; *--list*) [ -e "$HOME/once" ] && exit 1; touch "$HOME/once"; echo +prepare ;;
*--progress*) [ "$CASE" = cancel ] && { while [ ! -e "$HOME/pids" ]; do sleep 0.1; done; exit 1; }; cat > "$HOME/told"; [ "$CASE" = late ] && exit 1; exit 0 ;; *) echo "$*" >> "$HOME/said" ;; esac
''', **{f'bin/{x}': '#!/bin/sh\nwhile case "$1" in --*) ;; *) false ;; esac; do shift; done; exec "$@"\n' for x in ('kde-inhibit', 'systemd-inhibit')}})
        put(h / 'data/banananative/packer' / src, {'linux/tools/linux-pack.sh': f'''#!/bin/sh
echo "$1" > "$HOME/file"; while [ "$1" != --out ]; do shift; done; mkdir -p "$2"; echo "$DM_PACKER_COMMIT" > "$HOME/packer"; echo "progress 1 2 translate"; echo "stage: a step"
if [ "$CASE" = cancel ]; then   # (silent, deaf to TERM, and with a process in a session of its own that outlives its parent)
  trap "" TERM; (setsid sh -c 'trap "" TERM; echo $$ >> "$HOME/pids.part"; while :; do mkdir -p "$0/late"; sleep 0.1; done' "$2" &); while [ ! -s "$HOME/pids.part" ]; do sleep 0.1; done
  echo $$ >> "$HOME/pids.part"; mv "$HOME/pids.part" "$HOME/pids"; while :; do sleep 1; done
fi
 [ "$CASE" = fails ] && exit 3; printf '{(TSV % "New").encode("unicode_escape").decode()}' > "$2/pack.tsv"
 [ "$CASE" != other ] || sed -i 's/^title_id.*/title_id\t{OTHER}/' "$2/pack.tsv"; [ "$CASE" != unnamed ] || sed -i /^title_id/d "$2/pack.tsv"
'''})
        for f in [*(h / 'bin').iterdir(), h / f'app/usr/bin/nxhost_{GAME}', *(h / 'data/banananative/packer' / x for x in ('venv/bin/python', 'dotnet/dotnet', f'{src}/linux/tools/linux-pack.sh'))]: f.chmod(0o755)

    def prepare(self, case=''):
        (self.home / 'once').unlink(missing_ok=True); (self.home / 'said').unlink(missing_ok=True)
        env = {'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'), 'PATH': f'{self.home}/bin:/usr/bin:/bin', 'DISPLAY': ':99', 'NX_ZENITY': '1',
               'APPDIR': str(self.home / 'app'), 'CASE': case, 'DM_VK_LAYER_DIR': 'layer'}
        r = subprocess.run([shutil.which('dash') or 'sh', REPO / 'linux/appimage/AppRun'], env=env, capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
        return (self.home / 'said').read_text() if (self.home / 'said').exists() else r.stdout + r.stderr

    def test_the_old_pack_is_replaced_and_nothing_else(self):
        sd = self.home / 'sd'; put(sd, {'pk/pack.tsv': TSV % 'Old', 'pk/holiday.jpg': '', 'pk/layer/built': '', 'pk.new/mine': '', 'pk.old/mine': ''}); was = tree(sd)
        put(self.packs, {f'{GAME}.new/mine': '', f'{GAME}.old/mine': ''}); beside = tree(self.packs)
        for linked in (False, True):
            with self.subTest(linked=linked):
                if linked: P.shutil.rmtree(self.out); self.out.symlink_to(sd / 'pk')
                else: put(self.out, {'pack.tsv': TSV % 'Old', 'holiday.jpg': '', 'layer/built': ''})
                for case, says, name in (('fails', 'Preparing failed', 'Old'), ('cancel', 'Preparing stopped', 'Old'), ('late', 'Preparing stopped', 'Old'),
                                         ('other', f'its title ID is {OTHER}, not {GAME}', 'Old'), ('unnamed', f'its title ID is not in the pack made from it, not {GAME}', 'Old'), ('', 'New is ready', 'New')):
                    self.assertIn(says, self.prepare(case)); self.assertEqual((self.home / 'packer').read_text(), 'a' * 12 + '\n')
                    if case == 'cancel':
                        pids = (self.home / 'pids').read_text().split(); (self.home / 'pids').unlink(); self.assertEqual(len(pids), 2); self.assertFalse([n for n in pids if Path('/proc', n).exists()])
                    else: self.assertIn('# Shaders: 1 of 2\n# a step\n', (self.home / 'told').read_text())
                    self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % name); self.assertTrue((self.out / 'layer/built').exists())
                    self.assertEqual({k: v for k, v in tree(self.packs).items() if not k.startswith(GAME + '/') and k != GAME}, beside)
                self.assertEqual((self.out / 'holiday.jpg').exists(), not linked); self.assertEqual(tree(sd), was)


    def test_prepare_without_a_window(self):
        """AppRun --prepare <game file>: no zenity at all though a display is there, the packer's progress on standard output, a status that tells"""
        nup = self.home / f'Games/Game [{GAME}].nup'; put(self.out, {'pack.tsv': TSV % 'Old'})
        def run(*args, case=''):
            env = {'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'), 'PATH': f'{self.home}/bin:/usr/bin:/bin', 'DISPLAY': ':99',
                   'APPDIR': str(self.home / 'app'), 'CASE': case}
            r = subprocess.run([shutil.which('dash') or 'sh', REPO / 'linux/appimage/AppRun', '--prepare', *args], env=env, capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
            self.assertFalse((self.home / 'said').exists() or (self.home / 'told').exists(), 'a window was asked for')
            return r.returncode, r.stdout, r.stderr
        rc, out, err = run(); self.assertEqual((rc, out), (2, '')); self.assertIn('--prepare <game file', err)
        rc, out, err = run(self.home / 'Games/none.nup'); self.assertEqual((rc, out), (1, '')); self.assertIn('Game file not found', err)
        put(self.home, {'Games/no id.nup': ''}); rc, out, err = run(self.home / 'Games/no id.nup'); self.assertEqual((rc, out), (1, '')); self.assertIn('has no [title ID]', err)
        rc, out, err = run(nup, case='fails'); self.assertEqual((rc, out), (1, 'progress 1 2 translate\nstage: a step\n')); self.assertIn('Preparing failed', err)
        self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % 'Old')
        rc, out, err = run(nup); self.assertEqual((rc, out), (0, 'progress 1 2 translate\nstage: a step\n')); self.assertIn('New is ready', err)
        self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % 'New'); self.assertEqual((self.home / 'packer').read_text(), 'a' * 12 + '\n')

    def test_a_signal_stops_a_prepare_without_a_window(self):
        """One to the process group, or to AppRun's shell alone (what a frontend that knows only the process it started sends): the packer and all it started end,
        the stage is dropped, the status is 75 and the game keeps its pack"""
        put(self.out, {'pack.tsv': TSV % 'Old'})
        env = {'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'), 'PATH': f'{self.home}/bin:/usr/bin:/bin', 'APPDIR': str(self.home / 'app'), 'CASE': 'cancel'}
        for name, send in (('the group', lambda p, s: os.killpg(p.pid, s)), ('the shell alone', lambda p, s: p.send_signal(s))):
            for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
                with self.subTest(to=name, signal=sig.name):
                    (self.home / 'pids').unlink(missing_ok=True)
                    p = subprocess.Popen([shutil.which('dash') or 'sh', REPO / 'linux/appimage/AppRun', '--prepare', self.home / f'Games/Game [{GAME}].nup'], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                         text=True, stdin=subprocess.DEVNULL, start_new_session=True)
                    try:
                        end = time.monotonic() + 20   # (a Prepare that ends before the packer runs writes no pids: its own words say why)
                        while not (self.home / 'pids').exists():
                            if p.poll() is not None or time.monotonic() > end: self.fail(f'the packer did not start (status {p.poll()}): {p.communicate(timeout=5) if p.poll() is not None else "still running"}')
                            time.sleep(0.05)
                        send(p, sig); out, err = p.communicate(timeout=20)
                    finally:   # (a packer left running, deaf as it is, would outlive the test)
                        left = [int(n) for n in (self.home / 'pids').read_text().split() if Path('/proc', n).exists()] if (self.home / 'pids').exists() else []
                        for kill, n in ((os.killpg, p.pid), *((os.kill, n) for n in left)):   # (pack_run.py is in the shell's group, the packer in a session of its own;
                            try: kill(n, signal.SIGKILL)                                      # they hold the pipes communicate reads to their end)
                            except ProcessLookupError: pass
                        p.communicate()
                    self.assertFalse(left, 'the packer was left running')
                    self.assertEqual(len((self.home / 'pids').read_text().split()), 2)
                    self.assertEqual(p.returncode, 75); self.assertIn('Preparing stopped', err)
                    self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % 'Old'); self.assertFalse((self.home / 'said').exists()); self.assertEqual(sorted(x.name for x in self.packs.iterdir()), [GAME])

    def test_a_pack_of_another_game_is_not_put_in_place(self):
        """The folder is named by the title ID in the game file's name; a pack the packer made of another game, or of none, fails the Prepare and changes nothing"""
        nup = self.home / f'Games/Game [{GAME}].nup'; put(self.out, {'pack.tsv': TSV % 'Old', 'mine': ''}); was = tree(self.packs)
        env = {'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'), 'PATH': f'{self.home}/bin:/usr/bin:/bin', 'APPDIR': str(self.home / 'app')}
        for case, says in (('other', f'its title ID is {OTHER}, not {GAME}'), ('unnamed', f'its title ID is not in the pack made from it, not {GAME}')):
            with self.subTest(case=case):
                r = subprocess.run([shutil.which('dash') or 'sh', REPO / 'linux/appimage/AppRun', '--prepare', nup], env={**env, 'CASE': case}, capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
                self.assertEqual((r.returncode, r.stdout), (1, 'progress 1 2 translate\nstage: a step\n')); self.assertIn(says, r.stderr); self.assertIn('Nothing was changed', r.stderr)
                self.assertEqual(tree(self.packs), was); self.assertFalse((self.packs / OTHER).exists())

    def test_prepare_goes_on_without_a_way_to_keep_the_device_awake(self):
        """kde-inhibit and systemd-inhibit are only asked when they run a command here: one that refuses (systemd-inhibit over ssh: "Access denied") or is not there
        does not keep the packer from starting, and the first that works is the one used"""
        nup = self.home / f'Games/Game [{GAME}].nup'; b = self.home / 'bin'; works = (b / 'kde-inhibit').read_text()
        env = {'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'), 'PATH': f'{b}:/usr/bin:/bin', 'APPDIR': str(self.home / 'app'), 'CASE': ''}
        refuses = '#!/bin/sh\necho "Failed to inhibit: Access denied" >&2; exit 1\n'; silent = '#!/bin/sh\nexit 0\n'   # (silent: it says all went well and ran nothing)
        named = '#!/bin/sh\necho "$0" >> "$HOME/asked"\n' + works.split('\n', 1)[1]
        for kde, systemd, used in ((refuses, refuses, None), (None, refuses, None), (None, None, None), (silent, named, 'systemd-inhibit'), (refuses, named, 'systemd-inhibit'), (named, named, 'kde-inhibit'),
                                   (named, refuses, 'kde-inhibit')):
            with self.subTest(kde=kde, systemd=systemd):
                for x, text in (('kde-inhibit', kde), ('systemd-inhibit', systemd)):
                    (b / x).unlink(missing_ok=True)
                    if text: (b / x).write_text(text); (b / x).chmod(0o755)
                P.shutil.rmtree(self.out, ignore_errors=True); (self.home / 'asked').unlink(missing_ok=True)
                r = subprocess.run([shutil.which('dash') or 'sh', REPO / 'linux/appimage/AppRun', '--prepare', nup], env=env, capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
                self.assertEqual((r.returncode, r.stdout), (0, 'progress 1 2 translate\nstage: a step\n'), r.stderr); self.assertEqual((self.out / 'pack.tsv').read_text(), TSV % 'New')
                asked = {Path(x).name for x in (self.home / 'asked').read_text().splitlines()} if (self.home / 'asked').exists() else set()
                self.assertEqual(asked, {used} if used else set())   # (asked twice: to see that it works, then around the packer)

    def test_the_packer_gets_the_game_file_from_the_root(self):
        nup = self.home / f'Games/Game [{GAME}].nup'
        env = {'HOME': str(self.home), 'XDG_DATA_HOME': str(self.home / 'data'), 'XDG_CONFIG_HOME': str(self.home / 'cfg'), 'PATH': f'{self.home}/bin:/usr/bin:/bin', 'APPDIR': str(self.home / 'app'), 'CASE': ''}
        for given, cwd in ((nup.name, nup.parent), (f'Games/{nup.name}', self.home), (f'../Games/{nup.name}', self.home / 'bin')):
            with self.subTest(given=given):
                r = subprocess.run([shutil.which('dash') or 'sh', REPO / 'linux/appimage/AppRun', '--prepare', given], env=env, cwd=cwd, capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
                self.assertEqual(r.returncode, 0, r.stderr); self.assertEqual((self.home / 'file').read_text(), f'{nup}\n')


class Run(unittest.TestCase):
    def test_signals_end_the_command_and_all_it_started(self):
        for signals in ((signal.SIGTERM,), (signal.SIGHUP, signal.SIGTERM), (signal.SIGTERM, signal.SIGHUP), (signal.SIGTERM, signal.SIGTERM, signal.SIGINT)):
            for gap in (0, 0.0001, 0.02):
                with self.subTest(signals=signals, gap=gap), tempfile.TemporaryDirectory(prefix='nx test ') as t:
                    h = Path(t); put(h, {'bin/zenity': '#!/bin/sh\nexec cat > /dev/null\n', 'job': 'setsid sleep 60 & echo $! > "$0.pids"; echo $$ >> "$0.pids"; echo > "$0.ready"; wait\n'}); (h / 'bin/zenity').chmod(0o755)
                    p = subprocess.Popen([sys.executable, REPO / 'linux/appimage/pack_run.py', h / 'log', 'text', 'sh', h / 'job'], env={'PATH': f'{h}/bin:/usr/bin:/bin'}, stderr=subprocess.PIPE, text=True)
                    while not (h / 'job.ready').exists(): time.sleep(0.02)
                    for s in signals: p.send_signal(s); time.sleep(gap)
                    self.assertEqual((p.communicate(timeout=20)[1], p.returncode), ('', 75)); self.assertFalse([n for n in (h / 'job.pids').read_text().split() if Path('/proc', n).exists()])

    def test_only_a_window_that_closed_well_lets_the_pack_in(self):
        for window, rc in (('cat > /dev/null', 0), ('cat > /dev/null; exit 1', 75), ('cat > /dev/null; exit 5', 75), ('cat > /dev/null; exec sleep 60', 75), ('exec sleep 60', 75),
                           ('trap "" TERM; cat > /dev/null; while :; do sleep 1; done', 75)):
            with self.subTest(window=window), tempfile.TemporaryDirectory(prefix='nx test ') as t:
                h = Path(t); put(h, {'bin/zenity': f'#!/bin/sh\n{window}\n'}); (h / 'bin/zenity').chmod(0o755); start = time.monotonic()
                r = subprocess.run([sys.executable, '-c', 'import sys; sys.path.insert(0, sys.argv[1]); import pack_run as R; R.WINDOW_S = 1; sys.exit(R.run(sys.argv[2], "text", ["sh", "-c", "echo stage: done"]))',
                                    REPO / 'linux/appimage', h / 'log'], env={'PATH': f'{h}/bin:/usr/bin:/bin'}, capture_output=True, text=True, timeout=30)
                self.assertEqual((r.stderr, r.returncode), ('', rc)); self.assertLess(time.monotonic() - start, 8)

    def test_without_a_window_a_reader_that_stops_reading_holds_nothing(self):
        """text -: the lines go to standard output. A reader that never reads fills the pipe; a signal still ends the command and all it started, and a command that
        ended is still told, after the time a window would get"""
        lines = 'i=0; while [ $i -lt 20000 ]; do echo "progress $i 20000"; i=$((i+1)); done; echo > "$0.ready"'   # (far more than a pipe holds)
        for job, signals, rc in ((lines + '; setsid sleep 60 & echo $! > "$0.pids"; wait', (signal.SIGTERM,), 75), (lines + '; exit 3', (), 1), (lines, (), 0)):
            with self.subTest(signals=signals, rc=rc), tempfile.TemporaryDirectory(prefix='nx test ') as t:
                h = Path(t); put(h, {'job': job + '\n'})
                p = subprocess.Popen([sys.executable, '-c', 'import sys; sys.path.insert(0, sys.argv[1]); import pack_run as R; R.WINDOW_S = 1; sys.exit(R.run(sys.argv[2], "-", ["sh", sys.argv[3]]))',
                                      REPO / 'linux/appimage', h / 'log', h / 'job'], env={'PATH': '/usr/bin:/bin'}, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                try:
                    end = time.monotonic() + 20
                    while not (h / 'job.ready').exists():
                        self.assertIsNone(p.poll()); self.assertLess(time.monotonic(), end); time.sleep(0.02)
                    time.sleep(0.5)   # (the lines are read from the log and the pipe is full by now)
                    for s in signals: p.send_signal(s)
                    self.assertEqual(p.wait(timeout=15), rc); self.assertEqual(p.stderr.read(), b'')
                    if signals: self.assertFalse([n for n in (h / 'job.pids').read_text().split() if Path('/proc', n).exists()])
                    self.assertTrue(p.stdout.read().startswith(b'progress 0 20000\nprogress 1 20000\n'))
                finally: p.kill(); p.wait(); p.stdout.close(); p.stderr.close()

    def test_without_a_window_a_reader_gets_every_line(self):
        with tempfile.TemporaryDirectory(prefix='nx test ') as t:
            h = Path(t); put(h, {'job': 'i=0; while [ $i -lt 20000 ]; do echo "progress $i 20000"; echo noise; i=$((i+1)); done; echo "stage: done"\n'})
            r = subprocess.run([sys.executable, REPO / 'linux/appimage/pack_run.py', h / 'log', '-', 'sh', h / 'job'], env={'PATH': '/usr/bin:/bin'}, capture_output=True, text=True, timeout=60)
            self.assertEqual((r.returncode, r.stderr), (0, '')); out = r.stdout.splitlines()
            self.assertEqual((len(out), out[0], out[-2], out[-1]), (20001, 'progress 0 20000', 'progress 19999 20000', 'stage: done'))

    def test_a_window_that_stops_reading_holds_nothing(self):
        lines = 'i=0; while [ $i -lt 20000 ]; do echo "progress $i 20000"; i=$((i+1)); done; echo > "$0.ready"'   # (far more than a pipe holds)
        for window, job, signals, rc in (('exec sleep 60', lines, (), 75), ('head -c 9 > /dev/null; exec sleep 60', lines, (), 75), ('exec sleep 60', lines + '; exec sleep 60', (signal.SIGTERM,), 75),
                                         ('sleep 2; exec cat > "$0.got"', lines, (), 0), ('exec cat > "$0.got"', lines + '; exit 3', (), 1), ('exec 0<&-; exec sleep 60', lines, (), 75)):
            with self.subTest(window=window, signals=signals, rc=rc), tempfile.TemporaryDirectory(prefix='nx test ') as t:
                h = Path(t); put(h, {'bin/zenity': f'#!/bin/sh\n{window}\n', 'job': job + '\n'}); (h / 'bin/zenity').chmod(0o755)
                p = subprocess.Popen([sys.executable, '-c', 'import sys; sys.path.insert(0, sys.argv[1]); import pack_run as R; R.WINDOW_S = 4; sys.exit(R.run(sys.argv[2], "text", ["sh", sys.argv[3]]))',
                                      REPO / 'linux/appimage', h / 'log', h / 'job'], env={'PATH': f'{h}/bin:/usr/bin:/bin'}, stderr=subprocess.PIPE, text=True)
                try:
                    while not (h / 'job.ready').exists(): time.sleep(0.02)
                    time.sleep(0.5 if signals else 0)
                    for s in signals: p.send_signal(s)
                    self.assertEqual((p.communicate(timeout=15)[1], p.returncode), ('', rc))
                finally: p.kill(); p.communicate()
                if 'got' in window: self.assertTrue((h / 'bin/zenity.got').read_text().endswith('# Shaders: 19999 of 20000\n'))   # (a slow one still gets every line)


if __name__ == '__main__': unittest.main()
