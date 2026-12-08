"""pack_android.py rewrite_variants: a variant row's modules are rewritten a second time into <pack>/<variant>/, except a module whose build has no cuts of the variant
(the profile's patches.py VARIANT_CUTS has no entry for its build ID). That one gets only its key, '<rewrite_key> variant=<name> none', and no <module>.patched.bin: patch_nso.py
would write a copy without the mod that looks like the variant. patch_nso.py itself is not run for it (and not changed: it is in REWRITER, so a change re-keys every game's pack)."""
import importlib.util
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_nup  # noqa: E402

REPO = Path(__file__).resolve().parents[3]
spec = importlib.util.spec_from_file_location('pack_android', REPO / 'scripts/pack_android.py')
assert spec and spec.loader
pa = importlib.util.module_from_spec(spec); spec.loader.exec_module(pa)

WITH, WITHOUT = '%032x' % 0xA1, '%032x' % 0xB2   # a build with VARIANT_CUTS['43'], and one without
GAME_TSV = 'name\tTest\nmodules\tmain\nvariant\t43\tmain\t4:3\nbuild\tv0\t1.0.0\tmain=' + WITH + '\n'
PATCHES = f"VARIANT_CUTS = {{'43': {{'{WITH}': [(0, '00', '01', 'x')]}}}}\n"


class Profile:
    id = '0000000000000001'
    def __init__(self, d): self.dir = d
    def values(self, key): return [['43', 'main', '4:3']] if key == 'variant' else []


def nso(path, build_id):
    path.write_bytes(b'NSO0' + bytes(0x3c) + bytes.fromhex(build_id) + bytes(0x10))


class RewriteVariants(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.prof, self.out, self.exe = root / 'prof', root / 'pack', root / 'exefs'
        for d in (self.prof, self.out, self.exe): d.mkdir()
        (self.prof / 'game.tsv').write_text(GAME_TSV); (self.prof / 'patches.py').write_text(PATCHES)
        self.g = Profile(self.prof)
        self.runs = []
        real_call = pa.subprocess.call
        def fake_call(cmd, env=None, stdout=None, stderr=None):   # patch_nso.py: <src> <outdir> <module> --target android
            self.runs.append((env or {}).get('DM_PATCH_VARIANT'))
            out = Path(cmd[3]); out.mkdir(parents=True)
            for n in ('main.patched.bin', 'main.fixups.tsv', 'main.cuts.tsv', 'main.gates.tsv'): (out / n).write_text('x')
            return 0
        pa.subprocess.call = fake_call
        self.addCleanup(setattr, pa.subprocess, 'call', real_call)

    def build(self, bid):
        nso(self.exe / 'main', bid)
        pa.rewrite_variants('python', {'main': self.exe / 'main'}, self.out, self.g)
        return self.out / '43'

    def key(self, bid, tail):
        nso(self.exe / 'main', bid)
        return pa.rewrite_key(self.exe / 'main', self.g) + tail

    def test_build_with_cuts_is_rewritten_and_kept(self):
        v = self.build(WITH)
        self.assertEqual(self.runs, ['43'])
        self.assertTrue((v / 'main.patched.bin').is_file())
        self.assertEqual((v / 'main.android.key').read_text().strip(), self.key(WITH, ' variant=43'))
        self.build(WITH)
        self.assertEqual(self.runs, ['43'], 'the next run keeps it')
        (v / 'main.fixups.tsv').unlink()
        self.build(WITH)
        self.assertEqual(self.runs, ['43', '43'], 'a missing table forces the variant to be rewritten')

    def test_build_without_cuts_gets_the_none_key_only(self):
        v = self.build(WITHOUT)
        self.assertEqual(self.runs, [], 'patch_nso.py is not run for it')
        self.assertFalse((v / 'main.patched.bin').exists())
        self.assertEqual((v / 'main.android.key').read_text().strip(), self.key(WITHOUT, ' variant=43 none'))
        self.build(WITHOUT)
        self.assertEqual(self.runs, [])

    def test_old_cut_free_copy_is_removed_and_the_key_comes_last(self):
        v = self.out / '43'; v.mkdir()
        for n in ('main.patched.bin', 'main.fixups.tsv', 'main.cuts.tsv', 'main.gates.tsv', 'rewrite_main.log'): (v / n).write_text('old')
        (v / 'main.android.key').write_text(self.key(WITHOUT, ' variant=43') + '\n')   # nso() is written by build(); the old key is any stale one
        self.build(WITHOUT)
        self.assertEqual(sorted(p.name for p in v.iterdir()), ['main.android.key', 'rewrite_main.log'], 'the module and its tables go, the log stays')
        self.assertTrue((v / 'main.android.key').read_text().strip().endswith(' variant=43 none'))

    def test_none_key_with_a_module_beside_it_is_made_again(self):
        v = self.build(WITHOUT)
        (v / 'main.patched.bin').write_text('stray')   # a state the rewrite never leaves: the key says none and a module is there
        self.build(WITHOUT)
        self.assertFalse((v / 'main.patched.bin').exists())

    def test_cuts_added_later_make_the_variant(self):
        v = self.build(WITHOUT)
        (self.prof / 'patches.py').write_text(PATCHES.replace(WITH, WITHOUT))   # the profile's patches.py changed: its key (hashed into the rewrite key) is stale
        self.build(WITHOUT)
        self.assertEqual(self.runs, ['43'])
        self.assertTrue((v / 'main.patched.bin').is_file())
        self.assertTrue((v / 'main.android.key').read_text().strip().endswith(' variant=43'))

    def test_cuts_removed_later_drop_the_module(self):
        v = self.build(WITH)
        (self.prof / 'patches.py').write_text('VARIANT_CUTS = {}\n')
        self.build(WITH)
        self.assertFalse((v / 'main.patched.bin').exists())
        self.assertTrue((v / 'main.android.key').read_text().strip().endswith(' variant=43 none'))

    def test_profile_without_patches_py_is_left_to_patch_nso(self):
        (self.prof / 'patches.py').unlink()
        self.build(WITHOUT)
        self.assertEqual(self.runs, ['43'], 'it cannot be told here: the rewriter decides, as before')

    def test_upgrade_keys_follows_variant_keys(self):
        v = self.build(WITHOUT)
        keys = pa.rewrite_keys(self.exe / 'main', self.g, self.out)
        self.assertEqual(len(keys), len(set(keys)))
        (v / 'main.android.key').write_text(keys[-1] + ' variant=43 none\n')   # an earlier formula's key of the same rewrite, if there is one
        pa.upgrade_keys({'main': self.exe / 'main'}, self.out, self.g)
        want = keys[0] + ' variant=43 none' if keys[-1] != keys[0] else keys[-1] + ' variant=43 none'
        self.assertEqual((v / 'main.android.key').read_text().strip(), want)

    def test_stale_pre_variant_pack_code_only_leaves_old_game_tsv_and_adds_variant(self):
        """Audit C1: a pre-variant pack updated in place with rewrite_variants still keeps its old variant-less <pack>/game.tsv, yet 43/ is built and VariantState reads READY/NONE from the APK module list."""
        (self.out / 'game.tsv').write_text('name\tTest\nmodules\tmain\nbuild\tv0\t1.0.0\tmain=' + WITH + '\n')
        (self.out / 'main.patched.bin').write_text('base')
        (self.out / 'main.android.key').write_text('old-key\n')
        v = self.build(WITH)
        self.assertEqual(self.runs, ['43'])
        self.assertTrue((v / 'main.patched.bin').is_file())
        self.assertEqual((v / 'main.android.key').read_text().strip(), self.key(WITH, ' variant=43'))
        self.assertNotIn('\nvariant\t', (self.out / 'game.tsv').read_text())

        def jvm_state():
            if not (shutil.which('javac') and shutil.which('java')): return None
            test_java = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/VariantStateJvmTest.java'
            with tempfile.TemporaryDirectory() as d:
                (Path(d) / 'BuildConfig.java').write_text(test_nup.Launcher.STUB)   # VariantStateJvmTest reads Profile, which reads it
                subprocess.run(['javac', '-nowarn', '-encoding', 'UTF-8', '-sourcepath', str(REPO / 'android/app/src/main/java'), '-d', d, str(test_java), str(Path(d) / 'BuildConfig.java')], check=True, capture_output=True, text=True)
                r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.VariantStateJvmTest', 'of', str(self.out), '43', 'main'], check=True, capture_output=True, text=True)
                return r.stdout.strip()

        if shutil.which('javac') and shutil.which('java'):
            self.assertEqual(jvm_state(), 'READY')
        v = self.build(WITHOUT)
        self.assertFalse((v / 'main.patched.bin').exists())
        self.assertEqual((v / 'main.android.key').read_text().strip(), self.key(WITHOUT, ' variant=43 none'))
        self.assertNotIn('\nvariant\t', (self.out / 'game.tsv').read_text())
        if shutil.which('javac') and shutil.which('java'):
            self.assertEqual(jvm_state(), 'NONE')


if __name__ == '__main__':
    unittest.main()
