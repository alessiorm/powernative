"""scripts/pack_android.py's swap of a rewritten module into a pack (the phone's packer updates the user's pack in place): the module's files go in from its
staging folder by rename and its key file comes last, so a pack stopped before the key is written has a module without a key, which the launcher refuses.
Also: the check of the modules' builds against every build row of the profile."""
import os
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'scripts'))
import pack_android   # noqa: E402


class Romfs(unittest.TestCase):
    def test_combined_root_needs_both_programs_archives(self):
        with tempfile.TemporaryDirectory() as d:
            romfs = Path(d)
            for name in ('sts.arh', 'sts.ard', 'stso.arh', 'stso.ard'):
                (romfs / name).touch()
            self.assertTrue(pack_android.combined_xenoblade_romfs(0x0400453019AA8001, romfs))
            self.assertFalse(pack_android.combined_xenoblade_romfs(0x040015100B514001, romfs))
            (romfs / 'sts.ard').unlink()
            self.assertFalse(pack_android.combined_xenoblade_romfs(0x0400453019AA8001, romfs))


class Swap(unittest.TestCase):
    def test_swap_in_replaces_files_and_writes_the_key_last(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            (out / 'main.patched.bin').write_bytes(b'old'); (out / 'main.fixups.tsv').write_text('old\n')
            st = pack_android.staging(out, 'main'); st.mkdir()
            (st / 'main.patched.bin').write_bytes(b'new'); (st / 'main.fixups.tsv').write_text('new\n'); (st / 'build_src.sha256').write_text('x\n')
            (st / 'main.gates.tsv').touch()
            seen = []
            real = os.replace
            def spy(a, b): seen.append(Path(b).name); real(a, b)
            pack_android.os.replace = spy
            try: pack_android.swap_in(out, 'main', 'k target=android')
            finally: pack_android.os.replace = real
            self.assertEqual(seen[-1], 'main.android.key', 'the key must go in last')
            self.assertEqual((out / 'main.patched.bin').read_bytes(), b'new')
            self.assertEqual((out / 'main.fixups.tsv').read_text(), 'new\n')
            self.assertEqual((out / 'main.android.key').read_text(), 'k target=android\n')
            self.assertFalse(st.exists())

    def test_missing_staged_gate_leaves_the_existing_files_in_place(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            (out / 'main.patched.bin').write_bytes(b'old')
            st = pack_android.staging(out, 'main')
            st.mkdir()
            (st / 'main.patched.bin').write_bytes(b'new')
            (st / 'main.fixups.tsv').touch()
            with self.assertRaisesRegex(pack_android.Error, 'main.gates.tsv'):
                pack_android.swap_in(out, 'main', 'key')
            self.assertEqual((out / 'main.patched.bin').read_bytes(), b'old')
            self.assertFalse((out / 'main.android.key').exists())

    def test_existing_nro_requires_its_side_tables(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            (out / 'nro.tsv').write_text('nro0\tnro.nro\nrefused\tonline\n')
            for ext in ('patched.bin', 'fixups.tsv', 'android.key'):
                (out / f'nro0.{ext}').touch()
            self.assertEqual(pack_android.unfinished_nros(out), ['nro0 (nro0.gates.tsv missing)'])
            (out / 'nro0.gates.tsv').touch()
            self.assertEqual(pack_android.unfinished_nros(out), [])


class Builds(unittest.TestCase):
    def test_every_build_row_counts(self):
        class G:   # a profile with an update's row and the base's, as dm/games/game.py builds() gives them
            def builds(self): return {'v131072': {'display': 'unknown', 'main': 'aa', 'sdk': 'bb'}, 'v0': {'display': 'unknown', 'main': 'cc', 'sdk': 'dd'}}
        self.assertEqual(pack_android.unregistered(G(), {'main': 'aa', 'sdk': 'bb'}), {}, 'the update, named by the first row')
        self.assertEqual(pack_android.unregistered(G(), {'main': 'cc', 'sdk': 'dd'}), {}, 'the base, named by the last row')
        self.assertEqual(pack_android.unregistered(G(), {'main': 'ee', 'subsdk0': 'ff'}), {'main': ['aa', 'cc']}, 'an unknown main; a module no row names is not listed')


class ShaderPackageDigest(unittest.TestCase):
    def test_digest_tracks_relative_paths_and_content(self):
        with tempfile.TemporaryDirectory() as d:
            pkg = Path(d) / 'package'
            pkg.mkdir()
            shader = pkg / 'shader.bin'
            shader.write_bytes(b'old')
            before = pack_android.shader_package_digest(pkg)
            self.assertEqual(before, pack_android.shader_package_digest(pkg))
            shader.write_bytes(b'new')
            self.assertNotEqual(before, pack_android.shader_package_digest(pkg))
            after = pack_android.shader_package_digest(pkg)
            moved = pkg.rename(pkg.with_name('moved'))
            self.assertEqual(after, pack_android.shader_package_digest(moved))
            (moved / 'second.bin').touch()
            self.assertNotEqual(after, pack_android.shader_package_digest(moved))


class Progress(unittest.TestCase):
    """The phone's rewrite step: a tool run in process passes its progress lines on, placed in the module's share of the step's 1000 (Prepare's bar)"""
    def test_run_in_process_passes_progress_on_in_the_module_share(self):
        import io
        with tempfile.TemporaryDirectory() as d:
            tool = Path(d) / 'tool.py'
            tool.write_text("print('working')\nprint('progress 0 1000 load')\nprint('progress 500 1000 x18', flush=True)\nprint('progress 1000 1000 write')\n")
            out, real = io.StringIO(), sys.stdout
            sys.stdout = out
            try: rc = pack_android.run_in_process(tool, [], {}, Path(d) / 'tool.log', (200, 600))
            finally: sys.stdout = real
            self.assertEqual(rc, 0)
            self.assertEqual(out.getvalue().splitlines(), ['progress 200 1000 code', 'progress 500 1000 code', 'progress 800 1000 code'])
            self.assertIn('working', (Path(d) / 'tool.log').read_text())
            self.assertIn('progress 500 1000 x18', (Path(d) / 'tool.log').read_text(), 'the tool\'s own log keeps its lines')

    def test_nso_text_size(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / 'main'
            f.write_bytes(b'NSO0' + bytes(0x14) + (0x123400).to_bytes(4, 'little') + bytes(0x80))
            self.assertEqual(pack_android.nso_text_size(f), 0x123400)
            f.write_bytes(b'NOPE' + bytes(0x40))
            self.assertEqual(pack_android.nso_text_size(f), 0)

    def test_in_process_rewrite_retries_with_requested_front_size(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            tools = root / 'dm' / 'tools'
            tools.mkdir(parents=True)
            (tools / 'patch_nso.py').write_text(
                'import os, sys\n'
                'front = os.environ.get("DM_PATCH_FRONT")\n'
                'print(front or "first pass")\n'
                'if front is None: sys.exit(("DM_PATCH_FRONT", 0x50000))\n'
                'if front != "0x50000": sys.exit(1)\n', encoding='utf-8')
            log = root / 'rewrite.log'
            with patch.object(pack_android, 'REPO', root):
                self.assertEqual(pack_android.rewrite_in_process([], {}, log), 0)
            self.assertEqual(log.read_text().splitlines(), ['first pass', '0x50000'])
            self.assertNotIn('DM_REWRITE_IN_PROCESS', os.environ)
            self.assertNotIn('DM_PATCH_FRONT', os.environ)


if __name__ == '__main__':
    unittest.main()


class CopyOnExfat(unittest.TestCase):
    """Issue #360: exFAT storage under Android's FUSE (/mnt/media_rw) refuses chmod and utime, so shutil.copystat raised PermissionError at the end of Prepare"""

    def setUp(self):
        self.d = tempfile.TemporaryDirectory(); self.addCleanup(self.d.cleanup)
        self.src = Path(self.d.name) / 'src.bin'; self.src.write_bytes(os.urandom(300_000))
        os.utime(self.src, (1_600_000_000, 1_600_000_000))
        self.dst = Path(self.d.name) / 'dst.bin.partial'
        import shutil
        def deny(*a, **k): raise PermissionError(1, 'Operation not permitted')
        for mod, name in ((shutil, 'copystat'), (os, 'utime'), (os, 'chmod')):
            old = getattr(mod, name); setattr(mod, name, deny); self.addCleanup(setattr, mod, name, old)

    def test_copy_counted_completes_without_metadata(self):
        pack_android.copy_counted(self.src, self.dst, 'x')
        self.assertEqual(self.dst.read_bytes(), self.src.read_bytes())

    def test_copy_file_completes_without_metadata(self):
        pack_android.copy_file(self.src, self.dst)
        self.assertEqual(self.dst.read_bytes(), self.src.read_bytes())

    def test_current_copy_is_judged_by_size_not_time(self):
        pack_android.copy_file(self.src, self.dst)
        self.assertNotEqual(self.dst.stat().st_mtime_ns, self.src.stat().st_mtime_ns)
        self.assertTrue(pack_android.same_copy(self.src, self.dst))
        self.dst.write_bytes(b'short')
        self.assertFalse(pack_android.same_copy(self.src, self.dst))
        self.assertFalse(pack_android.same_copy(self.src, self.dst.with_name('none')))
