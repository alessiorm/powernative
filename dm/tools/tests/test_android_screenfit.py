"""The game window on large screens and under rounded corners (GameOrientation.java, OverlayInset.java with android/app/src/jvmtest's GameOrientationJvmTest): no fixed
orientation on a large screen, where the system letterboxes a landscape-locked window; the overlay's blocks inset by the window's rounded corners (issue #105).
The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import sys as _sys
from pathlib import Path as _Path
_sys.path.insert(0, str(_Path(__file__).resolve().parent))   # the tests folder, for javatext (unittest by file name does not add it)
import javatext  # noqa: E402
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
JAVA = REPO / 'android/app/src/main/java/dev/nxnative/android'
TESTS = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android'


class Wiring(unittest.TestCase):
    def test_activity_uses_orientation_rule(self):
        t = (JAVA / 'GameActivity.java').read_text(encoding='utf-8')
        self.assertIn('GameOrientation.fixedLandscape(', t)
        self.assertGreaterEqual(t.count('fitOrientation();'), 2)   # onCreate and onConfigurationChanged (a fold)
        self.assertIn('android:screenOrientation="sensorLandscape"', (REPO / 'android/app/src/main/AndroidManifest.xml').read_text(encoding='utf-8'))   # phones keep it

    def test_screen_shape_and_rotation_wiring(self):
        a = (JAVA / 'GameActivity.java').read_text(encoding='utf-8')
        self.assertIn('ScreenShape.CHOICE.equals(aspect)', a)   # Aspect ratio > Screen shape passes the window's shape
        self.assertIn('AspectHint.screenShape(', a)   # ScreenShape.ratio through AspectHint, the rule the Aspect ratio hint shares
        self.assertIn('ScreenShape.ratio(', (JAVA / 'AspectHint.java').read_text(encoding='utf-8'))
        self.assertIn('Prefs.rotationAuto(a, titleId)', a)   # Settings > Screen rotation: Automatic drops the orientation request
        gs = (JAVA / 'GameSettings.java').read_text(encoding='utf-8')
        self.assertIn('ScreenShape.CHOICE', gs)
        self.assertIn('Screen shape', gs)
        self.assertIn('R.string.common_screen_rotation', (JAVA / 'MainActivity.java').read_text(encoding='utf-8'))
        self.assertIn('defY()', (JAVA / 'TouchControls.java').read_text(encoding='utf-8'))   # a portrait window puts the picture at the top

    def test_overlay_uses_insets(self):
        t = (JAVA / 'GameActivity.java').read_text(encoding='utf-8')
        self.assertIn('RoundedCorner.POSITION_TOP_RIGHT', t)
        self.assertIn('setOnApplyWindowInsetsListener', t)   # recomputed whenever the insets change
        self.assertIn('fpsBlock.inset(', t)   # the blocks the host draws too, not only the views
        self.assertIn('void inset(', (JAVA / 'Overlay.java').read_text(encoding='utf-8'))


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class ScreenFitJvm(unittest.TestCase):
    def run_jvm(self, src, test, name):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(JAVA / src), str(TESTS / test)], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.' + name], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    def test_orientation(self): self.run_jvm('GameOrientation.java', 'GameOrientationJvmTest.java', 'GameOrientationJvmTest')
    def test_screen_shape(self):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(JAVA / 'ScreenShape.java'), str(JAVA / 'GameOrientation.java'),
                                str(TESTS / 'ScreenShapeJvmTest.java')], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.ScreenShapeJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    def test_overlay_inset(self): self.run_jvm('OverlayInset.java', 'OverlayInsetJvmTest.java', 'OverlayInsetJvmTest')


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
