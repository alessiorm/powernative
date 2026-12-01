"""JVM and source tests for SavesRoot (Settings > Folders > Saves folder)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/SavesRootJvmTest.java'

STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_PROFILES = "040074A01BF12000\\tDonkey Kong Bananza\\t22852\\tabcdef012345\\t458752 main=aa";
}
'''


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class SavesRootJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        d = Path(cls.tmp.name)
        (d / 'stub').mkdir()
        (d / 'stub/BuildConfig.java').write_text(STUB, encoding='utf-8')
        cls.classes = d / 'classes'
        res = subprocess.run(
            ['javac', '-Xlint:all,-try', '-Werror', '-d', str(cls.classes),
             str(SRC / 'Words.java'), str(SRC / 'SaveStore.java'),
             str(SRC / 'SaveMigrate.java'), str(SRC / 'SavesRoot.java'),
             str(TEST), str(d / 'stub/BuildConfig.java')],
            check=True, capture_output=True, text=True,
        )
        assert res.returncode == 0
        assert (cls.classes / 'dev/nxnative/android/SavesRoot.class').is_file()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_saves_root(self):
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run(
                ['java', '-ea', '-cp', str(self.classes), 'dev.nxnative.android.SavesRootJvmTest', d],
                capture_output=True, text=True,
            )
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith('ok savesroot'), r.stdout)


if __name__ == '__main__':
    unittest.main()
