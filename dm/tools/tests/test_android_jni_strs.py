"""nxlaunch.c's String[] arguments (android/app/src/main/cpp/jni_strs.h), compiled on the host against the JDK's jni.h with a stand-in JNIEnv
(android/app/src/jvmtest/c/t_jni_strs.c): local references freed for a large array, and a null element, a failed lookup or conversion an error; and the start's
log lines (launch_log.h, t_launch_log.c) with the player's canaries captured. Skipped without a JDK or cc."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
TESTS = [REPO / 'android/app/src/jvmtest/c/t_jni_strs.c', REPO / 'android/app/src/jvmtest/c/t_launch_log.c']


def jdk_include():
    javac = shutil.which('javac')
    if not javac:
        return None
    homes = [os.environ.get('JAVA_HOME'), str(Path(os.path.realpath(javac)).parents[1])]
    if Path('/usr/libexec/java_home').is_file():   # macOS: /usr/bin/javac is a stub
        homes.append(subprocess.run(['/usr/libexec/java_home'], capture_output=True, text=True).stdout.strip())
    for h in homes:
        if h and (Path(h) / 'include/jni.h').is_file():
            return Path(h) / 'include'
    return None


@unittest.skipUnless(jdk_include() and shutil.which('cc'), 'no JDK headers or cc')
class JniStrs(unittest.TestCase):
    def test_c(self):
        inc = jdk_include()
        plat = [p for p in inc.iterdir() if p.is_dir()]
        for test in TESTS:
            with self.subTest(test.name), tempfile.TemporaryDirectory() as t:
                exe = Path(t) / test.stem
                r = subprocess.run(['cc', '-std=c11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', f'-I{inc}',
                                    *[f'-I{p}' for p in plat], str(test), '-o', str(exe)], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                r = subprocess.run([str(exe)], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
