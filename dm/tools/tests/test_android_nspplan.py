"""The Android launcher's Switch files plan (NspPlan.java: NspExtract's key file check and its reading of nx_extract --contents) on the JVM: javac compiles it with
android/app/src/jvmtest's NspPlanJvmTest (made-up key values, no real keys and no game files). Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android/NspPlan.java'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/NspPlanJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class NspPlanJvm(unittest.TestCase):
    def test_plan(self):
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', d, str(SRC), str(TEST)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.NspPlanJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith('ok '), r.stdout)


if __name__ == '__main__':
    unittest.main()
