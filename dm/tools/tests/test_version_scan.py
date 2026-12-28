"""One registered build can derive shaders independently of another build's map."""
import ast
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / d) for d in ('dm/games', 'dm/gfx/tools', 'scripts')]
import game
import pack_android
import shader_split


class VersionScan(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.prof = self.root / 'profile'
        self.prof.mkdir()
        self.pkg = self.root / 'pkg'
        self.pkg.mkdir()
        self.text = ('build\tv0\t1.0\tmain=' + '11' * 16 + '\n'
                     'build\tv42\t1.1\tmain=' + '22' * 16 + '\nshader_versions\tv0\n')
        (self.prof / 'game.tsv').write_text(self.text + 'shader_scan\tv42\t2\n')
        self.g = game.Game(self.prof)
        self.marker = self.pkg / 'scan-version.txt'

    def test_build_and_count(self):
        main = self.root / 'main'
        with patch.object(shader_split, 'GAME', self.g):
            for value, expected in ((0x22, 'v42'), (0x11, None), (0x33, None)):
                main.write_bytes(b'NSO0' + bytes(60) + bytes([value]) * 32)
                self.assertEqual(shader_split.scan_build([main]), expected)
            rows = [('vs.bin', 0, 'vertex', 'a'), ('ps.bin', 0, 'pixel', 'b')]
            shader_split.validate_scan('v42', dict(rows=rows, bad=[]))
            for invalid in [dict(rows=rows, bad=['broken']), dict(rows=rows[:1], bad=[]), dict(rows=[], bad=[])]:
                with self.assertRaises(SystemExit):
                    shader_split.validate_scan('v42', invalid)

    def test_package_version(self):
        self.assertFalse(pack_android.scan_package(self.g, self.pkg, 0))
        with self.assertRaises(pack_android.Error): pack_android.scan_package(self.g, self.pkg, 42)
        self.marker.write_text('v42\n')
        self.assertTrue(pack_android.scan_package(self.g, self.pkg, 42))
        with self.assertRaises(pack_android.Error): pack_android.scan_package(self.g, self.pkg, 0)

    def test_table_selection(self):
        # The builder runs the translator at module level. Exercise its table resolver in isolation.
        src = ROOT / 'dm/gfx/tools/vk_android_build.py'
        node = next(n for n in ast.parse(src.read_text()).body if isinstance(n, ast.ClassDef) and n.name == '_Tables')
        env = dict(Path=Path, sys=sys)
        exec(compile(ast.Module(body=[node], type_ignores=[]), str(src), 'exec'), env)
        tables = env['_Tables']
        for name in ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv'):
            (self.prof / name).touch()
            (self.root / name).touch()
        self.assertFalse(tables(self.g, self.pkg).generated)
        self.marker.write_text('v42\n')
        self.assertEqual(len(tables(self.g, self.pkg).generated), 4)
        self.assertEqual(tables(self.g, self.pkg).table('shader_map.tsv'), self.root / 'shader_map.tsv')
        (self.root / 'shader_facts.tsv').unlink()
        with self.assertRaises(SystemExit): tables(self.g, self.pkg)

    def test_invalid_profiles(self):
        for row in ('v0', 'v43', 'v42\t0', 'v42\twrong', 'v42\nshader_scan\tv42'):
            (self.prof / 'game.tsv').write_text(self.text + 'shader_scan\t' + row + '\n')
            with self.assertRaises(ValueError): game.Game(self.prof).scan_builds()
