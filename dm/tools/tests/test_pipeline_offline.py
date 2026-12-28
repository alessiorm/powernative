"""Offline prewarm profiles must work without any driver cache or run log."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from scripts import pipeline_offline as offline
import game


class Offline(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.out = root / 'out'
        folder = root / '0400000000000000'
        folder.mkdir()
        # The keys the Android build's header needs (game.py header_one), which generate checks.
        (folder / 'game.tsv').write_text('build\tv1\t1.0\tmain=' + 'a' * 32 + '\nname\tTest\nmodules\tmain sdk\nprogram_id\t0400000000000000\n'
                                         'romfs_marker\tmarker\nmem_reserve\t0x468000000\nmem_alias\t0x200000000\nmem_stack\t0x10000000\napp_pool\t0x240000000\n')
        self.g = game.Game(folder)
        self.vs = '1' * 16
        self.fs = [str(n) * 16 for n in range(2, 7)]
        rows = [f'vs\t0\tvertex\t{self.vs}\tsource']
        for i, key in enumerate(self.fs):
            rows.append(f'ps\t{i}\tpixel\t{key}\tsource')
        rows += ['cs\t0\tcompute\t7777777777777777\tC', 'cs\t1\tcompute\t8888888888888888\tC']
        self.g.table('shader_map.tsv').write_text('\n'.join(rows) + '\n')
        pairs = ''.join(f'{self.vs}\t{k}\n' for k in self.fs)
        self.g.table('shader_pairs.tsv').write_text(pairs)
        self.g.table('pso_pairs.tsv').write_text(pairs + f'{self.fs[0]}\t{self.vs}\n')

    def test_no_gameplay(self):
        offline.generate(self.g, self.out, 1, 2)
        out = game.Game(self.out / self.g.id)
        self.assertEqual(len(list(offline.lines(out.table('offline_inventory.tsv')))), 7)
        self.assertEqual(len(list(offline.lines(out.table('vk_prewarm_graphics.tsv')))), 2)
        self.assertEqual(list(offline.lines(out.table('vk_prewarm_compute.tsv'))), [['7' * 16]])
        self.assertFalse(out.table('vk_prewarm.tsv').exists())
        self.assertFalse(self.g.table('vk_prewarm_compute.tsv').exists())
        with self.assertRaises(ValueError):
            offline.generate(self.g, self.out, 0)

    def test_cheat_files(self):
        """The Android catalog refuses a profile whose cheats row names a missing file."""
        name = 'cheats/' + 'A' * 16 + '.txt'
        (self.g.dir / 'cheats').mkdir()
        (self.g.dir / name).write_text('[A]\n')
        with (self.g.dir / 'game.tsv').open('a') as f: f.write(f'cheats\t{name}\n')
        offline.generate(game.Game(self.g.dir), self.out, 0)
        self.assertEqual((self.out / self.g.id / name).read_text(), '[A]\n')

    def test_a_profile_the_build_refuses_is_not_kept(self):
        with (self.g.dir / 'game.tsv').open('a') as f: f.write('fps_target\t45\n')
        with self.assertRaises(SystemExit): offline.generate(game.Game(self.g.dir), self.out, 0)
        self.assertFalse((self.out / self.g.id).exists())

    def test_preserve_measured_draws(self):
        text = ('recipe\t1\nbuild\tv1\tmain=' + 'a' * 32 + '\nstate\t1\tsamples=1\ttopo=3\n'
                'state\t2\tsamples=1\ttopo=3\tdepth_clamp=1\n')
        text += ''.join(f'draw\t1\t{self.vs}\t{k}\twait_us=28000\n' for k in self.fs[:3])
        self.g.table('vk_prewarm.tsv').write_text(text)
        offline.generate(self.g, self.out, 0)
        self.assertEqual((self.out / self.g.id / 'vk_prewarm.tsv').read_text(), text)
