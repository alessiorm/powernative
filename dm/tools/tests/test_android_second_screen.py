"""Second-screen setting compatibility, display eligibility and the Auto trigger."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class SecondScreen(unittest.TestCase):
    def test_policy(self):
        app = Path(__file__).resolve().parents[3] / 'android/app/src'
        with tempfile.TemporaryDirectory() as out:
            sources = [app / kind / 'java/dev/nxnative/android' / name for kind, name in (
                ('main', 'SecondScreenPolicy.java'), ('jvmtest', 'SecondScreenPolicyJvmTest.java'))]
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', out, *sources], check=True)
            subprocess.run(['java', '-ea', '-cp', out, 'dev.nxnative.android.SecondScreenPolicyJvmTest'], check=True)
