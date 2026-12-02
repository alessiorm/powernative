"""Mod shader selection, overlay priority, and build cache publication."""
from os import replace
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'gfx' / 'tools'))
import mod_shaders as mods  # noqa: E402


class ModShaders(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.one = self.root / 'one'
        self.two = self.root / 'two'
        self.out = self.root / 'out'
        self.one.mkdir()
        self.two.mkdir()
        self.base = self.root / 'base.lib'
        self.base.write_bytes(b'base')
        self.game = mods.G.load('0100152000022000')

    def test_first_overlay_file_wins(self):
        (self.one / 'same').write_text('first')
        (self.two / 'same').write_text('second')
        (self.two / 'extra').write_text('extra')
        self.assertEqual(mods.mod_files([self.one, self.two]), [
            (self.two / 'extra', 'extra'), (self.one / 'same', 'same'),
        ])

    def test_actual_scan_caches_a_mod_with_no_shaders(self):
        (self.one / 'note.txt').write_text('test fixture')
        self.assertEqual(mods.prepare(self.game, self.base, [self.one], self.out), 0)
        self.assertFalse((self.out / mods.LIB).exists())
        with patch.object(mods, 'scan', side_effect=AssertionError('a cached mod must not rescan')):
            self.assertEqual(mods.prepare(self.game, self.base, [self.one], self.out), 0)

    def test_new_shader_build_invalidates_with_the_base_or_overlay(self):
        (self.one / 'asset').write_text('version one')

        def scan(game, files, work, overlays):
            (work / 'shader_map.tsv').write_text(
                '00000000.bin\tgroup\tvs\t1111111111111111\t/source\n'
                '00000001.bin\tgroup\tps\t2222222222222222\t/source\n',
                encoding='utf-8',
            )

        def build(pkg, directory, env, keys):
            self.assertEqual(keys, ['2222222222222222'])
            self.assertEqual(env['DM_GAMES_FIRST'], '1')
            out = Path(directory) / f'v-{mods.shader_layer.chain_version()}'
            out.mkdir(parents=True)
            (out / mods.LIB).write_bytes(b'mod library')
            return 0

        with patch.object(mods, 'scan', side_effect=scan), \
                patch.object(mods.shader_layer, 'kept_keys', return_value={'1111111111111111'}), \
                patch.object(mods.shader_layer, 'run_build', side_effect=build) as translate:
            def prepare():
                return mods.prepare(self.game, self.base, [self.one], self.out)

            self.assertEqual(prepare(), 0)
            self.assertEqual((self.out / mods.LIB).read_bytes(), b'mod library')
            self.assertEqual(prepare(), 0)
            self.assertEqual(translate.call_count, 1)
            self.base.write_bytes(b'new base library')
            self.assertEqual(prepare(), 0)
            (self.one / 'asset').write_text('version two, more data')
            self.assertEqual(prepare(), 0)
            self.assertEqual(translate.call_count, 3)

            def interrupted_replace(source, dest):
                if dest.name == 'result.json':
                    raise OSError('interrupted publication')
                return replace(source, dest)

            (self.one / 'asset').write_text('version three')
            with patch.object(mods.os, 'replace', side_effect=interrupted_replace):
                with self.assertRaisesRegex(OSError, 'interrupted publication'):
                    prepare()
            self.assertFalse((self.out / 'result.json').exists())
            self.assertEqual(prepare(), 0)
            self.assertEqual(translate.call_count, 5)


if __name__ == '__main__':
    unittest.main()
