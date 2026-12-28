"""Player pipeline contributions round-trip through the launcher and the Vulkan seed compiler."""
import contextlib
import io
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
from scripts import pipeline_harvest as harvest
import vk_prewarm as vk
import game

TITLE = '0400C3F00006E000'
MODULE = 'a' * 32
VS, FS = '1' * 16, '2' * 16
HEADER = f'BNP1\t{TITLE}\t3710792d\tmain={MODULE}\n'


def row(wait=22000, color=37):
    state = vk.recipe_state([f'cfmt0={color}', 'ncolor=1', 'samples=1', 'topo=3', 'att0.mask=15'])
    return f'draw\t{VS}\t{FS}\t{state.rstrip(bytes(1)).hex()}\t345\t36000\t{wait}\n'


class Contributions(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = Path(tmp.name)
        (self.d / 'game.tsv').write_text(f'build\tv1\t1.0\tmain={MODULE}\n')
        (self.d / 'shader_map.tsv').write_text(f'vs.bin\t0\tvertex\t{VS}\tsource\nps.bin\t0\tpixel\t{FS}\tsource\n')
        self.p = game.Game(self.d)
        self.f = self.d / (TITLE + '-pipelines.txt')

    def test_merge_and_repeat(self):
        self.f.write_text(HEADER + row() + row(56000, 44) + row(4000, 3))
        rows = {k: v for _, k, v in harvest.observations(self.f)}
        result = harvest.merge(self.p, 'v1', rows, 16000, 1)
        if result is None: self.fail('expected a new pipeline recipe')
        self.assertIn('cfmt0=44', result[0])
        path = self.d / 'vk_prewarm.tsv'
        harvest.write(self.p, result, path)
        result = harvest.merge(self.p, 'v1', rows, 16000, 10)
        if result is None: self.fail('expected a new pipeline recipe')
        self.assertEqual(result[2], 1)
        harvest.write(self.p, result, path)
        self.assertIsNone(harvest.merge(self.p, 'v1', rows, 16000, 10))
        self.assertEqual(len(vk.parse(vk.recipe_list(self.p, path)[1])[2]), 2)

    def test_cost_order_only_in_the_runtime_seed(self):
        path = self.d / 'vk_prewarm.tsv'
        for wait, color in [(18000, 37), (90000, 44), (18000, 50)]:
            self.f.write_text(HEADER + row(wait, color))
            rows = {k: v for _, k, v in harvest.observations(self.f)}
            harvest.write(self.p, harvest.merge(self.p, 'v1', rows, 16000, 10), path)

        def colors(**options):
            data = vk.recipe_list(self.p, path, **options)[1]
            return [r[vk.REC.size] for r, kind in vk.parse(data)[2]]

        self.assertEqual(colors(), [37, 44, 50])
        self.assertEqual(colors(pair_costs={}), [44, 37, 50])
        source = path.read_text()
        path.write_text(source.replace('\twait_us=18000', '', 1))
        self.assertEqual(colors(pair_costs={(VS, FS): 120}), [37, 44, 50])
        # A draw without any time is a typical one (the median of the known times), not a free one.
        self.assertEqual(colors(pair_costs={}), [44, 37, 50])
        path.write_text(source.replace('\twait_us=18000', ''))
        self.assertEqual(colors(pair_costs={}), [37, 44, 50])
        path.write_text(source.replace('wait_us=18000', 'wait_us=4294967296'))
        with self.assertRaisesRegex(ValueError, 'invalid draw wait'):
            colors()

    def test_invalid_or_unrepresentable(self):
        for text in [row(), HEADER.replace("BNP1", "BNP2") + row(), HEADER.replace('3710792d', '00000000') + row(),
                     HEADER + row().strip() + '\tPRIVATE', HEADER + row().replace(VS, '../')]:
            self.f.write_text(text)
            with self.assertRaises(ValueError):
                list(harvest.observations(self.f))
        self.f.write_text(HEADER + row(color=999) + row().replace(VS, FS))
        rows = {k: v for _, k, v in harvest.observations(self.f)}
        self.assertIsNone(harvest.merge(self.p, 'v1', rows, 0, 10))
        self.f.write_text(HEADER + row())
        with self.assertRaisesRegex(ValueError, 'no matching build'):
            harvest.main([str(self.f)])

    def test_explicit_build_disambiguates_identical_modules(self):
        with (self.d / 'game.tsv').open('a') as f:
            f.write(f'build\tv2\t1.1\tmain={MODULE}\n')
        profile = game.Game(self.d)
        profile.id = TITLE
        self.f.write_text(HEADER + row())
        out = self.d / 'out'
        args = [str(self.f), '--out', str(out)]
        with mock.patch.object(game, 'all_games', return_value=[profile]), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaisesRegex(ValueError, 'no matching build'):
                harvest.main(args)
            self.assertEqual(harvest.main(args + ['--build', 'v2']), 0)
        self.assertIn('build\tv2\t', (out / TITLE / 'vk_prewarm.tsv').read_text())

    def test_longer_wait_with_short_build_does_not_hide_eligible_draw(self):
        self.p.id = TITLE
        other = self.d / 'other-pipelines.txt'
        self.f.write_text(HEADER + row())
        other.write_text(HEADER + row(78000).replace('36000', '5000'))
        out = self.d / 'out'
        with mock.patch.object(game, 'all_games', return_value=[self.p]):
            for paths in [(self.f, other), (other, self.f)]:
                self.assertEqual(harvest.main([*map(str, paths), '--out', str(out)]), 0)
                self.assertIn('wait_us=22000', (out / TITLE / 'vk_prewarm.tsv').read_text())

    def test_unusable_files_are_skipped(self):
        """A mod's extra module, an unregistered build, an unknown title or a damaged file must not stop the other players' lists."""
        inbox, out = self.d / 'inbox', self.d / 'out'
        inbox.mkdir()

        def put(name, text): (inbox / f'{name}-pipelines.txt').write_text(text)
        def run():
            err = io.StringIO()
            with mock.patch.object(game, 'all_games', return_value=[self.p]), contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
                return harvest.main([str(inbox), '--out', str(out)]), err.getvalue()

        self.p.id = TITLE   # (the profile folder of this test is a temporary one)
        put('good', HEADER + row())
        put('mod', HEADER.strip() + '\tsubsdk9=' + 'b' * 32 + '\n' + row(color=44))
        put('unregistered', HEADER.replace(MODULE, 'c' * 32) + row(color=44))
        put('unknown', HEADER.replace(TITLE, '0' * 16) + row(color=44))
        code, err = run()
        self.assertEqual(code, 0)
        for name in ('mod', 'unregistered', 'unknown'): self.assertIn(f'{name}-pipelines.txt', err)
        self.assertNotIn('good-pipelines.txt', err)
        table = out / TITLE / 'vk_prewarm.tsv'
        self.assertEqual(table.read_text().count('\ndraw\t'), 1)
        put('damaged', HEADER + row(color=50) + 'draw\tabc\n')
        table.unlink()
        code, err = run()
        self.assertEqual(code, 1)
        self.assertIn('[RED] skipped a damaged file', err)
        self.assertNotIn('cfmt0=50', table.read_text())
        (inbox / 'binary-pipelines.txt').write_bytes(b'\xff\xfe')
        self.assertIn('binary-pipelines.txt', run()[1])

    def test_color_attachments(self):
        for count in (3, 8):
            last = count - 1
            body = vk.recipe_state(['samples=1', f'ncolor={count}', f'cfmt{last}=37', f'att{last}.mask=15'])
            result = harvest.merge(self.p, 'v1', {(VS, FS, body): (22000, 36000, -1)}, 16000, 10)
            if result is None: self.fail('expected a new pipeline recipe')
            self.assertIn(f'att{last}.mask=15', result[0])
            self.assertEqual(result[1][vk.REC.size:-4], body)
            invalid = bytearray(body)
            invalid[144 + last * 8 + 1] = 19
            self.assertFalse(harvest.portable(invalid))
        for index, value in ((40, 9), (49, 5)):
            invalid = bytearray(body)
            invalid[index] = value
            self.assertFalse(harvest.portable(invalid))

    def test_static_pairs(self):
        (self.d / 'shader_pairs.tsv').write_text(f'# cover: {FS} {VS}\n{VS}\t{FS}\n' * 3)
        self.assertEqual(list(game.static_graphics(self.p)), [(VS, FS, '1', '0')])
        self.assertIn('dm_vk_graphics_count = 1;', game.graphics_seed(self.p)[-1])

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'needs a JDK')
    def test_android_export(self):
        java = ROOT / 'android/app/src/main/java/dev/nxnative/android/PipelineExport.java'
        test = self.d / 'Export.java'
        test.write_text('''package dev.nxnative.android;
import java.io.File;
public class Export {
    public static void main(String[] args) throws Exception {
        File dir = new File(args[0]);
        System.out.println(PipelineExport.write(dir, args[1], new File(dir, PipelineExport.name(args[1]))));
    }
}''')
        subprocess.run(['javac', '-d', str(self.d), str(java), str(test)], check=True)
        (self.d / 'pipeline-draws.tsv.prev').write_text(HEADER + row(78000))
        (self.d / 'pipeline-draws.tsv').write_text(HEADER + row() + 'PRIVATE\n' +
            HEADER.replace("BNP1", "BNP2") + row(120000) +
            HEADER.strip() + '\tmain=' + MODULE + '\n' + row(120000) +
            HEADER + row(120000).replace(VS, '0' * 16) + row(4294967296) +
            HEADER.replace(TITLE, '0' * 16) + row(90000) + HEADER + row().strip() + '\tPRIVATE\n')
        result = subprocess.check_output(['java', '-cp', str(self.d), 'dev.nxnative.android.Export', str(self.d), TITLE])
        self.assertEqual(result.strip(), b'1')
        self.assertNotIn('PRIVATE', self.f.read_text())
        entries = list(harvest.observations(self.f))
        self.assertEqual(len(entries), 1)
        self.assertEqual(entries[0][2][0], 78000)

        # The longest wait alone only qualifies at thresholds up to 5 ms.
        (self.d / 'pipeline-draws.tsv').write_text(HEADER + row(90000).replace('36000', '5000') + row())
        result = subprocess.check_output(['java', '-cp', str(self.d), 'dev.nxnative.android.Export', str(self.d), TITLE])
        self.assertEqual(result.strip(), b'2')
        self.assertEqual({v[:2] for _, _, v in harvest.observations(self.f)}, {(90000, 5000), (78000, 36000)})
