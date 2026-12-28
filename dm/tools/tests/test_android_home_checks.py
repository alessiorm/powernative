"""Home's checks of its games after an app update: a kept verdict stands while the rewriter and the game's profile are the same (RewriteKey.judge), the checks run on a few
threads with the selected game first (CheckLine), and Home says that they run. The JVM part is HomeChecksJvmTest; skipped without a JDK."""
import hashlib
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/HomeChecksJvmTest.java'


# The code that decides PackCheck.code, besides the files RewriteKey.judge hashes: {file: methods}
JUDGES = {'RewriteKey.java': ('buildRows', 'strip', 'keys', 'part'), 'PackCheck.java': ('codeNow', 'uiStamp', 'uiStampOf', 'variantModules'),
          'VariantState.java': ('noneSuffix', 'suffix', 'current')}
CHECKED = ('1', '123fb3ad89ea051b')   # RewriteKey.CHECK and the digest of that code


def method(src, name):
    """A static method's text without its comments and white space (strings are kept as they are)"""
    m = re.search(r'^    (?:private )?static [^\n=;]*?\b%s\(.*?(?:\}\n|^    \}\n)' % name, src, re.S | re.M)
    first = m.group(0).split('\n', 1)[0]
    text = first if first.endswith('}') else src[m.start():src.index('\n    }\n', m.start()) + 7]
    return re.sub(r'("(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\')|//[^\n]*|/\*.*?\*/|\s+', lambda t: t.group(1) or '', text, flags=re.S)


class HomeChecks(unittest.TestCase):
    def test_a_changed_check_raises_its_version(self):
        h = hashlib.sha256()
        for f, names in JUDGES.items():
            src = (SRC / f).read_text(encoding='utf-8')
            for n in names: h.update((method(src, n) + '\n').encode())
        version = re.search(r'String CHECK = "(\w+)";', (SRC / 'RewriteKey.java').read_text(encoding='utf-8')).group(1)
        self.assertEqual((version, h.hexdigest()[:16]), CHECKED, 'the code behind PackCheck.code changed: raise RewriteKey.CHECK if a verdict can differ (kept ones '
                         'would outlive the app update), then write the new pair into CHECKED')

    def test_a_destroyed_home_leaves_the_checks_alone(self):
        main = (SRC / 'MainActivity.java').read_text(encoding='utf-8')
        self.assertRegex(main, r'void refresh\(\) \{\n\s*if \(isDestroyed\(\)\) return;')

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_judge_and_line(self):
        with tempfile.TemporaryDirectory(prefix='homechecks_') as td:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', td, str(SRC / 'RewriteKey.java'), str(SRC / 'CheckLine.java'), str(SRC / 'HomeChecks.java'), str(TEST)], check=True)
            r = subprocess.run(['java', '-cp', td, 'dev.nxnative.android.HomeChecksJvmTest'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(r.stdout.startswith('ok '), r.stdout)

    def test_the_shader_check_line_does_not_build_home_again(self):
        """Home's own checks put games into the line: a rebuild for it started all of them over and took the controller off the tiles"""
        main = (SRC / 'MainActivity.java').read_text(encoding='utf-8')
        tick = re.search(r'private void sampleTick\(\).*?\n    \}\n', main, re.S).group(0)
        self.assertEqual(re.findall(r'.*refresh\(\).*', tick), [tick[tick.index('            if (gameBox == null)'):].split('\n', 1)[0]])
        self.assertIn('ti.recheck.run()', main)

    def test_a_rebuild_keeps_the_selected_game_and_the_focus(self):
        main = (SRC / 'MainActivity.java').read_text(encoding='utf-8')
        refresh = main[main.index('void refresh() {'):]
        self.assertLess(refresh.index('boolean onTiles = inside(focus, gameBox)'), refresh.index('gameBox.removeAllViews()'))
        self.assertLess(refresh.index('keepSelected = selected().game.orderId()'), refresh.index('gameBox.removeAllViews()'))
        self.assertIn('startSelection(row, onTiles)', refresh)

    def test_verdict_is_not_tied_to_the_install_time(self):
        code = (SRC / 'PackCheck.java').read_text(encoding='utf-8')
        self.assertIn('Verdict.stamp(id.toString(), judge)', code)
        self.assertNotIn('Verdict.stamp(id.toString(), apk)', code)

    def test_launch_does_not_announce_an_addition(self):
        main = (SRC / 'MainActivity.java').read_text(encoding='utf-8')
        self.assertIn('addWithPack(dir, id, pack, null, !run)', main)
        guard = main.index('if (!announce || games.size() <= before) return true;')
        self.assertLess(guard, main.index('R.string.home_added_name'))
        launch = main[main.index('private void launchGame(Game card, String runSave'):]
        self.assertIn('addedToast.cancel()', launch)

    def test_home_has_no_thread_per_card(self):
        main = (SRC / 'MainActivity.java').read_text(encoding='utf-8')
        body = re.search(r'private void check\(Game card.*?\n    \}\n', main, re.S).group(0)
        self.assertNotIn('nx-pack-check', body)   # (the thread each card had)
        self.assertIn('Background.STATE.add(ti', body)
        self.assertIn('Background.CODE.add(entry', body)
        self.assertIn('PackCheck.code(this, pack,', body)
        self.assertNotIn('Pack.read(', body)
        self.assertIn('homeChecks.find(card.gameDir) != entry', body)
        self.assertIn('st.setClickable(false)', main)
        self.assertIn('R.string.home_rescan_games', main)


if __name__ == '__main__':
    unittest.main()
