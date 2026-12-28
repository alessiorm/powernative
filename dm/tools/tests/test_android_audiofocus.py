"""The game's audio focus on Android (AudioFocus.java with android/app/src/jvmtest's AudioFocusJvmTest): a permanent loss (another app playing while the game is minimized)
gets no gain from Android, so the return to the game asks for the focus again; otherwise the sound stayed suspended (Native.audioInterrupt) with the game running.
A permanent loss while the game is on screen (another app playing on a second screen or in split screen) has no return to wait for, so it does not suspend the sound.
The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android/AudioFocus.java'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/AudioFocusJvmTest.java'
ACTIVITY = REPO / 'android/app/src/main/java/dev/nxnative/android/GameActivity.java'


class Wiring(unittest.TestCase):
    def test_other_display_is_separate_from_game_audio(self):
        manifest = ET.parse(REPO / 'android/app/src/main/AndroidManifest.xml')
        ns = '{http://schemas.android.com/apk/res/android}'
        components = {c.get(ns + 'name'): c for c in manifest.find('application')}
        screen = components['.SecondScreenActivity']
        hold = components['.SecondScreenActivity$Hold']
        self.assertNotEqual(screen.get(ns + 'process'), components['.GameActivity'].get(ns + 'process'))
        self.assertEqual(screen.get(ns + 'process'), hold.get(ns + 'process'))
        self.assertEqual(hold.get(ns + 'exported'), 'false')
        source = ACTIVITY.with_name('SecondScreenActivity.java').read_text(encoding='utf-8')
        self.assertIn('BIND_AUTO_CREATE | BIND_IMPORTANT', source)
        self.assertIn('unbindService(previous)', source)

    def test_late_host_start_records_activity_resume(self):
        t = ACTIVITY.read_text(encoding='utf-8')
        resume = t[t.index('protected void onResume()'):t.index('protected void onPause()')]
        self.assertLess(resume.index('resumedNow = true'), resume.index('if (!started) return'))
        setup = t.split('private void hostSetup() {', 1)[1].split('\n    }', 1)[0]
        self.assertRegex(setup, r'if \(resumedNow\) \{\s*(?://[^\n]*\n\s*)?Native\.lifecycle\(3\);')

    def test_activity_uses_it(self):
        t = ACTIVITY.read_text(encoding='utf-8')
        self.assertIn('setOnAudioFocusChangeListener(this::focusChanged, ui)', t)
        self.assertIn('boolean intr = focusState.changed(f, !stopped);', t)   # the listener goes through AudioFocus, which is told whether the game is on screen
        self.assertIn('Native.audioInterrupt(intr);', t)
        self.assertIn('focusState.requested(g)', t)                          # every request's answer is recorded
        start = t[t.index('protected void onStart()'):t.index('protected void onResume()')]
        self.assertIn('focusState.askAgain()', start)                        # the return asks again
        self.assertLess(start.index('focusState.askAgain()'), start.index('Native.lifecycle(2)'))   # before the host resumes the sound

    def test_constants_match_android(self):
        # AudioManager.AUDIOFOCUS_GAIN / _LOSS / _LOSS_TRANSIENT / _LOSS_TRANSIENT_CAN_DUCK
        t = SRC.read_text(encoding='utf-8')
        self.assertIn('GAIN = 1, LOSS = -1, LOSS_TRANSIENT = -2, LOSS_TRANSIENT_CAN_DUCK = -3', t)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class AudioFocusJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC), str(TEST)], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.AudioFocusJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
