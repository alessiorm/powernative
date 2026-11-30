"""Whether a pack holds a game's native variant (android/.../VariantState.java, VariantStateJvmTest): READY / NONE / MISSING from the pack's own keys and modules, and the env a
start gives (the variant and its shape; Screen shape alone when the pack lacks it and the host's camera follows the shape; nothing otherwise). Pure Java: skipped without a JDK.
The Python parts read the wiring: the launcher's start asks VariantState on both of its variant branches, and the profile carries the variant's modules from game.tsv."""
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


class Wiring(unittest.TestCase):
    def test_start_guards_both_variant_branches(self):
        t = (JAVA / 'GameActivity.java').read_text(encoding='utf-8')
        self.assertIn('VariantState.of(packDir', t)
        self.assertEqual(len(re.findall(r'VariantState\.env\(', t)), 2, 'Screen shape on a variant (Fire Emblem) and a fixed 4:3 choice both go through VariantState')
        self.assertEqual(t.count('settingsEnv(id, packDir(), '), 2, 'both callers pass the pack folder')
        self.assertNotIn('settingsEnv(id, genv)', t)
        self.assertNotIn('env.add("DM_PATCH_VARIANT=" + variant)', t, 'no unguarded DM_PATCH_VARIANT')

    def test_profile_carries_the_variant_modules(self):
        g = (REPO / 'android/app/build.gradle').read_text(encoding='utf-8')
        self.assertIn('variantModsOf', g)
        p = (JAVA / 'Profile.java').read_text(encoding='utf-8')
        self.assertIn('List<String> variantModules(String name)', p)
        self.assertIn('p.variantMods = c.length > 32', p)

    def test_the_pack_check_reads_the_none_key_and_the_module(self):
        t = (JAVA / 'PackCheck.java').read_text(encoding='utf-8')
        self.assertIn('VariantState.current(', t)
        self.assertIn('.patched.bin', t)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Jvm(unittest.TestCase):
    def test_variant_state(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'BuildConfig.java').write_text(test_nup.Launcher.STUB)   # Profile reads it
            c = subprocess.run(['javac', '-nowarn', '-encoding', 'UTF-8', '-sourcepath', str(REPO / 'android/app/src/main/java'), '-d', d, str(TESTS / 'VariantStateJvmTest.java'), str(Path(d) / 'BuildConfig.java')],
                               capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.VariantStateJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
