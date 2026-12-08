"""Game settings > Aspect ratio: which choice suits the screen (android/.../AspectHint.java, AspectHintJvmTest), for every game that has an Aspect ratio row. The profiles are the real
game.tsv aspect and variant rows (read as build.gradle does), the windows are the shapes a handheld, a phone and a foldable give, and the pack's state of the native variant is each of
ready / missing / none. The hint is advice from the profile's data alone (no game or build ID in the Java); it names a native variant only for a window of the variant's own shape, never
Screen shape in place of a native mode the pack does not have yet, and Screen shape only where the game follows the window's shape. The Python parts read the wiring."""
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_nup  # noqa: E402

REPO = Path(__file__).resolve().parents[3]
JAVA = REPO / 'android/app/src/main/java/dev/nxnative/android'
TESTS = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android'
GAMES = REPO / 'dm/games'

OOT, DKB, MKW, TENNIS, FE, POKOPIA = '0400486024DEC000', '040074A01BF12000', '0400C3F00006E000', '0400D4201C6EA000', '04007EF01F8AE000', '0400A3A01EE4C000'
STATES = ('READY', 'MISSING', 'NONE')


def rows(game, key):
    out = []
    for line in (GAMES / game / 'game.tsv').read_text(encoding='utf-8').splitlines():
        c = line.split('\t')
        if c[0] == key: out.append(c)
    return out


def profile_line(game):
    """variants, aspect rows and variant modules as build.gradle variantsOf / aspectsOf / variantModsOf make them"""
    variants = ','.join(f'{r[1].strip()}={lab.strip()}' for r in rows(game, 'variant') if len(r) > 1 and r[1].strip()
                        for lab in (r[3].strip() if len(r) > 3 and r[3].strip() else r[1].strip()).split('|'))
    aspects = ','.join(r[1].strip() for r in rows(game, 'aspect') if len(r) > 1 and r[1].strip())
    mods = ';'.join(f'{r[1].strip()}={(r[2].strip() if len(r) > 2 and r[2].strip() else "main")}' for r in rows(game, 'variant') if len(r) > 1 and r[1].strip())
    return '\t'.join([game, variants, aspects, mods])


class Wiring(unittest.TestCase):
    def test_the_start_and_the_hint_share_the_screen_shape(self):
        a = (JAVA / 'GameActivity.java').read_text(encoding='utf-8')
        self.assertEqual(a.count('AspectHint.screenShape('), 2, 'both Screen shape branches of the start')
        self.assertIn('static boolean fixedLandscape(android.app.Activity a, String titleId)', a)
        s = (JAVA / 'GameSettings.java').read_text(encoding='utf-8')
        self.assertIn('AspectHint.of(prof', s)
        self.assertIn('GameActivity.fixedLandscape(a, g.titleId)', s)
        self.assertIn('getCurrentWindowMetrics()', s)
        for f in ('AspectHint.java', 'ScreenShape.java', 'GameOrientation.java'):
            self.assertNotIn('import android.', (JAVA / f).read_text(encoding='utf-8'), f)

    def test_no_game_in_the_java(self):
        t = (JAVA / 'AspectHint.java').read_text(encoding='utf-8')
        self.assertIsNone(re.search(r'0400[0-9A-F]{12}|[0-9a-f]{32}', t))


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Jvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.td = tempfile.TemporaryDirectory(prefix='aspecthint_')
        t = cls.t = Path(cls.td.name).resolve()
        (t / 'BuildConfig.java').write_text(test_nup.Launcher.STUB)
        c = subprocess.run(['javac', '-nowarn', '-encoding', 'UTF-8', '-sourcepath', str(REPO / 'android/app/src/main/java'), '-d', str(t / 'classes'), str(TESTS / 'AspectHintJvmTest.java'), str(t / 'BuildConfig.java')],
                           capture_output=True, text=True)
        assert c.returncode == 0, c.stderr
        (t / 'profiles.tsv').write_text('\n'.join(profile_line(g) for g in (OOT, DKB, MKW, TENNIS, FE, POKOPIA)) + '\n', encoding='utf-8')
        r = subprocess.run(['java', '-cp', str(t / 'classes'), 'dev.nxnative.android.AspectHintJvmTest', str(t / 'profiles.tsv')], capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr
        lines = r.stdout.strip().splitlines()
        assert lines[-1] == 'done', r.stdout
        cls.out = {}
        for ln in lines[:-1]:
            g, w, s, k, lab = ln.split('|')
            cls.out[(g, w, s)] = (k, None if lab == 'null' else lab)

    @classmethod
    def tearDownClass(cls): cls.td.cleanup()

    def hint(self, game, window, state='READY'): return self.out[(game, window, state)]

    def test_the_real_profiles_have_what_the_rest_assumes(self):
        self.assertEqual(profile_line(OOT).split('\t')[1:], ['', '21:9,4:3,10:9,1:1', ''])
        self.assertEqual(profile_line(POKOPIA).split('\t')[1:], ['43=4:3', 'screen', '43=main'])
        self.assertEqual(profile_line(FE).split('\t')[1:], ['43=4:3,43=screen,219=21:9', '', '43=main;219=main'])

    def test_games_with_camera_shapes(self):
        # Ocarina of Time, Donkey Kong Bananza, Mario Kart World, Mario Tennis Fever: aspect rows 21:9, 4:3, 10:9, 1:1 and no native variant. Screen shape follows any window shape
        for g in (OOT, DKB, MKW, TENNIS):
            for state in STATES:
                for w in ('4:3', '4:3 a little off', '3:2', '20:9', '1:1', 'portrait locked', 'portrait free'):
                    self.assertEqual(self.hint(g, w, state), ('SCREEN', None), (g, w, state))
                for w in ('16:9', 'unknown'):
                    self.assertEqual(self.hint(g, w, state), ('SHIPPED', None), (g, w, state))

    def test_pokopia(self):
        # aspect screen (taller than 16:9 only), variant 43 = 4:3
        for w in ('4:3', '4:3 a little off'):
            self.assertEqual(self.hint(POKOPIA, w, 'READY'), ('NATIVE', '4:3'), w)
            self.assertEqual(self.hint(POKOPIA, w, 'MISSING'), ('NATIVE_SOON', '4:3'), w + ': the native mode fits once the pack is updated, not Screen shape instead')
            self.assertEqual(self.hint(POKOPIA, w, 'NONE'), ('SCREEN', None), w + ': the game build has no native mode: Screen shape, which the host camera follows')
        for state in STATES:
            for w in ('3:2', '1:1', 'portrait free'):   # a portrait window turned to 4:5 gives 1:1
                self.assertEqual(self.hint(POKOPIA, w, state), ('SCREEN', None), (w, state))
            for w in ('16:9', '20:9', 'portrait locked', 'unknown'):   # 16:9 or wider keeps 16:9
                self.assertEqual(self.hint(POKOPIA, w, state), ('SHIPPED', None), (w, state))

    def test_fire_emblem(self):
        # variant 43 labelled 4:3 and screen; no camera shapes: without the variant the host follows nothing
        for w in ('4:3', '4:3 a little off'):
            self.assertEqual(self.hint(FE, w, 'READY'), ('NATIVE', '4:3'), w)
            self.assertEqual(self.hint(FE, w, 'MISSING'), ('NATIVE_SOON', '4:3'), w)
            self.assertEqual(self.hint(FE, w, 'NONE'), ('SHIPPED', None), w + ': no variant, no camera: as shipped')
        for w in ('3:2', '1:1', 'portrait free'):
            self.assertEqual(self.hint(FE, w, 'READY'), ('SCREEN', None), w)
            self.assertEqual(self.hint(FE, w, 'MISSING'), ('SHIPPED', None), w + ': Screen shape is the variant, which the pack lacks')
            self.assertEqual(self.hint(FE, w, 'NONE'), ('SHIPPED', None), w)
        for state in STATES:
            for w in ('16:9', 'unknown'):
                self.assertEqual(self.hint(FE, w, state), ('SHIPPED', None), (w, state))
        # variant 219 labelled 21:9: its own shape is native; any other window wider than 16:9 is Screen shape on it (GameActivity.settingsEnv, AspectHint.wideShape)
        self.assertEqual(self.hint(FE, '21:9', 'READY'), ('NATIVE', '21:9'))
        self.assertEqual(self.hint(FE, '21:9', 'MISSING'), ('NATIVE_SOON', '21:9'))
        for w in ('20:9', 'portrait locked'):   # the landscape lock turns a portrait 9:20 window to 20:9
            self.assertEqual(self.hint(FE, w, 'READY'), ('SCREEN', None), w)
            for state in ('MISSING', 'NONE'):
                self.assertEqual(self.hint(FE, w, state), ('SHIPPED', None), w + ' ' + state + ': Screen shape on a wide window is the 21:9 variant, which the pack lacks')

    def test_report(self):
        """The expected hint per game and window (state ready), for the log"""
        names = {OOT: 'Ocarina of Time', DKB: 'Donkey Kong Bananza', MKW: 'Mario Kart World', TENNIS: 'Mario Tennis Fever', FE: 'Fire Emblem', POKOPIA: 'Pokopia'}
        for g, n in names.items():
            print(f'  {n:22}', ' '.join(f'{w}={self.hint(g, w)[0]}{"(" + self.hint(g, w)[1] + ")" if self.hint(g, w)[1] else ""}' for w in ('4:3', '3:2', '16:9', '20:9', '21:9', '1:1')))


if __name__ == '__main__':
    unittest.main()
