# dm/games/game.py's profile-key validation, on a synthetic profile: pso_gpu (the GPU architectures the app's offline pipeline archive is made for, beside pso_mtl4) takes, none and no others,
# and a profile without the key generates its header unchanged; romfs_check (a RomFS file line that tells a version's data apart) takes <path> <line> <expected | main>;
# the game's upscaler shaders (the launcher's Game's upscaler) are the compute shaders its shader map found in agl_ndsr.pck;
# scene_arg (a 3D scene choice passed as game arguments) takes <name> <scale | -> <arguments> <label>;
# the low-RAM keys (low_ram_place_part_mb, low_ram_img_cache_max_mb, low_ram_app_pool_mb: Android, devices of 12 GB or less) take MiB in their ranges and generate 0 when unset;
# low_ram_app_pool_mb from 1024 MiB to below the profile's app_pool; rt_pool (a render target pool's movz, loader.c) takes a checked word and needs render_cfg and a low-RAM key
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
GAME = REPO / 'dm/games/game.py'
ID = '0100000000F0F000'
TSV = ('title_id\t' + ID + '\nname\tTest\nprogram_id\t' + ID + '\nmodules\tmain\nromfs_marker\tromfs.img\n'   # what a header needs beside the keys under test
       'mem_reserve\t0x100000\nmem_alias\t0x100000\nmem_stack\t0x100000\napp_pool\t0x100000\n')


def header(rows):
    """game.py header of a synthetic profile with these extra rows: (exit code, its output)"""
    with tempfile.TemporaryDirectory() as d:
        Path(d, ID).mkdir()
        (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
        r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')],
                           env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
    return r.returncode, (r.stderr + r.stdout).strip()


class DepthCopy(unittest.TestCase):
    def test_shader_pair(self):
        pair = 'vk_depth_copy\t0123456789abcdef\tfedcba9876543210\n'
        self.assertEqual(header(pair), (0, ''))
        self.assertEqual(header(pair.replace('\n', '\tdown\n')), (0, ''))
        for rows in (pair + pair, pair.replace('\n', '\tup\n'), pair.replace('\n', '\tdown\tdown\n'), pair.replace('0123456789abcdef', '123'),
                     pair.replace('fedcba9876543210', 'invalid'), 'vk_depth_copy\t0123456789abcdef\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0)
            self.assertIn('vk_depth_copy', out)


class ConcurrentHeaders(unittest.TestCase):
    def test_host_and_graphics_publish_the_same_header(self):
        from concurrent.futures import ThreadPoolExecutor
        from threading import Barrier
        from unittest.mock import patch
        from dm.games.game import write_if_changed

        ready = Barrier(2)
        replace = Path.replace
        def publish(path, target):
            ready.wait(timeout=10)   # both writers have finished their temporary file
            return replace(path, target)

        with tempfile.TemporaryDirectory() as d:
            header = Path(d, 'game_profile.h')
            with patch.object(Path, 'replace', publish), ThreadPoolExecutor(2) as pool:
                list(pool.map(lambda _: write_if_changed(header, 'profile'), range(2)))
            self.assertEqual(list(Path(d).iterdir()), [header])
            self.assertEqual(header.read_bytes(), b'profile')
            before = header.stat().st_mtime_ns
            write_if_changed(header, 'profile')
            self.assertEqual(header.stat().st_mtime_ns, before)


class HeaderEncoding(unittest.TestCase):
    def test_title_is_utf8_under_legacy_locale(self):
        title = 'Profile – with an en dash'
        with tempfile.TemporaryDirectory() as d:
            profile = Path(d, ID)
            profile.mkdir()
            (profile / 'game.tsv').write_text(TSV.replace('name\tTest', f'name\t{title}'), encoding='utf-8')
            output = profile / 'game.h'
            env = {**os.environ, 'DM_GAMES_DIR': d, 'PYTHONUTF8': '0',
                   'PYTHONCOERCECLOCALE': '0', 'LC_ALL': 'C'}
            subprocess.run([sys.executable, str(GAME), 'header', ID, str(output)], env=env, check=True)
            self.assertIn(f'#define DM_GAME_NAME "{title}"'.encode('utf-8'), output.read_bytes())


class OcclusionStop(unittest.TestCase):   # occlusion_stop (vka_exec.c oq_report, DM_VK_OQ_STOP's default): on / off, 0 when unset
    def test_rows(self):
        for rows, want in (('', '0'), ('occlusion_stop\toff\n', '0'), ('occlusion_stop\ton\n', '1')):
            with tempfile.TemporaryDirectory() as d:
                Path(d, ID).mkdir()
                (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
                r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('#define DM_GAME_OCCLUSION_STOP ' + want + '\n', (Path(d, ID) / 'game.h').read_text())

    def test_rejected(self):
        rc, out = header('occlusion_stop\t1\n')
        self.assertNotEqual(rc, 0)
        self.assertIn('occlusion_stop must be on or off', out)


class PsoGPU(unittest.TestCase):
    def test_valid_tokens(self):
        for rows in ('', 'pso_mtl4\ton\npso_gpu\tg18p\n', 'pso_mtl4\ton\npso_gpu\tapplegpu_g19p\n',   # without the key: the header is made as before, no message
                     'pso_mtl4\ton\npso_gpu\tg18p g19p\n', 'pso_mtl4\ton\npso_gpu\tg14s g15s g16s g17p\n'):
            rc, out = header(rows)
            self.assertEqual((rc, out), (0, ''), rows)

    def test_rejected_tokens(self):
        for rows in ('pso_gpu\tnone\n',                     # none is not a value: absence of the key says no archive of its own
                     'pso_mtl4\ton\npso_gpu\tg18p none\n', 'pso_gpu\tx g18p!\n', 'pso_gpu\tg14s g15s g16s g17p g18p\n',
                     'pso_gpu\tapplegpu_g19p,x\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(': pso_gpu takes 1-4 whitespace-separated GPU architectures', out, rows)


class RomfsCheck(unittest.TestCase):
    def test_valid_rows(self):
        for rows in ('romfs_check\tSystem/RegionLangMask.txt\t4\tmain\n', 'romfs_check\tSystem/RegionLangMask.txt\t2\tNormal\nromfs_check\ta/b.txt\t1\tJPja USen\n',
                     'romfs_check\tFs.bin.zst\tkey:ReleaseName\t002\n'):
            self.assertEqual(header(rows), (0, ''), rows)

    def test_rejected_rows(self):
        for rows in ('romfs_check\tSystem/RegionLangMask.txt\t4\n', 'romfs_check\t/abs.txt\t1\tmain\n', 'romfs_check\ta/../b.txt\t1\tmain\n',
                     'romfs_check\ta.txt\t0\tmain\n', 'romfs_check\ta.txt\tx\tmain\n', 'romfs_check\ta.txt\t1\ta|b\n', 'romfs_check\ta.txt\t1\t \n',
                     'romfs_check\ta.bin\tkey:\t002\n', 'romfs_check\ta.bin\tkey:a-b\t002\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(': romfs_check takes <path in the RomFS> <line, from 1, or key:<name> of a MessagePack map>', out, rows)


MAP = ('# kind: evidence  Test shaders\n# column 5 records where each key first appears\npackage\tindex\tstage\tdm_ctl_sha16\tsource\n'
       'cs_other.bin\t1\tcompute\tc56db3d5a0f1b5af\t/Lib/agl/agl_resource.Nin_Ounce_NVN2.release.sarc.zs/agl_ndsr.pck#NDSR@0x124900\n'
       'cs_other.bin\t2\tcompute\t7629d857a0a93833\t/Lib/agl/agl_resource.Nin_Ounce_NVN2.debug.sarc.zs/agl_ndsr.pck#NDSR@0xeb4c0\n'
       'cs_other.bin\t3\tcompute\t7629d857a0a93833\t/Lib/agl/agl_resource.Nin_Ounce_NVN2.release.sarc.zs/agl_ndsr.pck#NDSR@0x124a00\n'   # a key twice: once
       'ps_other.bin\t4\tpixel\t0e423e497f1e3355\t/Lib/agl/agl_resource.Nin_Ounce_NVN2.release.sarc.zs/agl_ndsr.pck#NDSR@0x1247d8\n'   # the pack's draw shaders: not the upscaler
       'cs_other.bin\t5\tcompute\t0123456789abcdef\t/Lib/agl/agl_resource.Nin_Ounce_NVN2.release.sarc.zs/agl_common.sharcb#BAHS@0x40\n')


def macros(shader_map):
    """The upscaler macros of a synthetic profile's header, with this shader map (None: none)"""
    with tempfile.TemporaryDirectory() as d:
        Path(d, ID).mkdir()
        (Path(d, ID) / 'game.tsv').write_text(TSV)
        if shader_map is not None: (Path(d, ID) / 'shader_map.tsv').write_text(shader_map)
        subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, check=True, capture_output=True)
        return [l for l in (Path(d, ID) / 'game.h').read_text().splitlines() if 'UPSCALER' in l]


class UpscalerKeys(unittest.TestCase):
    def test_from_shader_map(self):
        none = ['#define DM_GAME_UPSCALER_KEYS ""', '#define DM_GAME_UPSCALER_N 0']   # the launcher hides the setting
        self.assertEqual(macros(None), none)
        self.assertEqual(macros(MAP.split('cs_other.bin')[0]), none)
        self.assertEqual(macros(MAP), ['#define DM_GAME_UPSCALER_KEYS "7629d857a0a93833,c56db3d5a0f1b5af"', '#define DM_GAME_UPSCALER_N 2'])

class SceneArg(unittest.TestCase):
    def test_valid_rows(self):
        for rows in ('scene_arg\ts075\t0.75\t-a={s} -b={s}\t75%: 3D 1440x810\n', 'scene_arg\tfixed\t-\t-no_render_dynres_enabled\tNo dynamic resolution\n'):
            self.assertEqual(header(rows), (0, ''), rows)

    def test_rejected_rows(self):
        for rows, msg in (('scene_arg\tx\t0.75\t-a={s}\n', 'scene_arg takes'),                     # no label
                          ('scene_arg\ta/b\t0.75\t-a={s}\tX\n', 'scene_arg takes'),
                          ('scene_arg\tx\t0.75\ta={s}\tX\n', 'scene_arg takes'),                   # not an argument
                          ('scene_arg\tx\t0.75\t-a={s}|b\tX\n', 'scene_arg takes'),
                          ('scene_arg\tx\tbig\t-a={s}\tX\n', 'scene_arg takes'),
                          ('scene_arg\tx\t0.75\t-a=1\tX\n', 'goes into the arguments'),             # a scale it does not use
                          ('scene_arg\tx\t5\t-a={s}\tX\n', 'goes into the arguments'),
                          ('scene_arg\tx\t-\t-a={s}\tX\n', 'needs a scale'),
                          ('scene_arg\tx\t0.5\t-a={s}\tX\nscene_arg\tx\t0.6\t-a={s}\tY\n', 'the name is taken')):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(msg, out, rows)


class TexCopyStaging(unittest.TestCase):   # tex_copy_staging (hle_nvn.c copy_keep): <main build ID>:<aligned return address offset>, and the two defines it makes
    def header_text(self, rows):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return (Path(d, ID) / 'game.h').read_text()

    def test_row(self):
        h = self.header_text('tex_copy_staging\t93a79c77da81f7f15db021c5c7431eb4:0x32bd78\n')
        self.assertIn('#define DM_GAME_TEX_COPY_STAGING_BUILD "93a79c77da81f7f15db021c5c7431eb4"\n', h)
        self.assertIn('#define DM_GAME_TEX_COPY_STAGING_PC 0x32bd78\n', h)

    def test_none(self):   # without the key: no call site, so no copy keeps its bytes
        h = self.header_text('')
        self.assertIn('#define DM_GAME_TEX_COPY_STAGING_BUILD ""\n', h)
        self.assertIn('#define DM_GAME_TEX_COPY_STAGING_PC 0\n', h)

    def test_rejected_rows(self):
        for rows in ('tex_copy_staging\t93a79c77da81f7f15db021c5c7431eb4\n',            # no offset
                     'tex_copy_staging\t93a79c77da81f7f15db021c5c7431eb:0x32bd78\n',     # a build ID one digit short
                     'tex_copy_staging\t93A79C77DA81F7F15DB021C5C7431EB4:0x32bd78\n',    # build IDs are lower case, as fixups.tsv writes them
                     'tex_copy_staging\t93a79c77da81f7f15db021c5c7431eb4:0x32bd7a\n',    # not an instruction boundary
                     'tex_copy_staging\t93a79c77da81f7f15db021c5c7431eb4:0x0\n',
                     'tex_copy_staging\t93a79c77da81f7f15db021c5c7431eb4:3325304\n'):    # the offset is hexadecimal
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(': tex_copy_staging takes a main build ID and an aligned return address offset', out, rows)


RC = 'render_cfg\t0123456789abcdef0123456789abcdef\t0x223e0b0\t2\t16\t0x0\t0x8\t2048x1152/1024x576,1920x1080/960x540\toriginal=2048x1152\tmax_render=1280x720\tmin=720\n'
RQ = 'render_quality\tquality=boost:2\tperformance=normal:1\n'


class RenderCfg(unittest.TestCase):   # render_cfg + render_quality (hle_render.c): the header's rows, the row checks and the keys it excludes
    def header_text(self, rows):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return (Path(d, ID) / 'game.h').read_text()

    def test_rows(self):
        h = self.header_text(RC + RQ + 'android_window\toriginal\n')
        self.assertIn('#define DM_GAME_RENDER_CFG {{"0123456789abcdef0123456789abcdef", 0x223e0b0, 2, 16, 0x0, 0x8, {{2048, 1152, 1024, 576}, {1920, 1080, 960, 540}}, 2048, 1152, 1280, 720, 720}}', h)
        self.assertIn('#define DM_GAME_NRENDER_CFG 1', h)
        self.assertIn('#define DM_GAME_RENDER_QUALITY {1, 2, 0, 1}', h)
        self.assertIn('#define DM_GAME_RENDER_DEFAULT_OUT "original"', h)

    def test_none(self):   # without the keys: no row, the default output 1920x1080
        h = self.header_text('')
        self.assertIn('#define DM_GAME_NRENDER_CFG 0', h)
        self.assertIn('#define DM_GAME_RENDER_QUALITY {0, 0, 0, 0}', h)
        self.assertIn('#define DM_GAME_RENDER_DEFAULT_OUT "1920x1080"', h)

    def test_rejected_rows(self):
        bad = [RC.replace('\t2\t16', '\t3\t16'),                  # 3 slots, 2 sizes
               RC.replace('\t16\t', '\t12\t'),                    # stride not a multiple of 8
               RC.replace('\t0x8\t', '\t0x4\t'),                  # fields overlap
               RC.replace('min=720', 'min=700'),
               RC.replace('\tmin=720', ''),
               RC.replace('original=2048x1152', 'original=0x1152'),
               RC.replace('/960x540', '/960'),
               RC.replace('0123456789abcdef', 'xyz', 1)]
        for rows in bad:
            rc, out = header(rows + RQ)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(': render_cfg takes <main build ID (32 hex)>', out, rows)

    def test_quality_row(self):
        for rows in (RC, RC + RQ + RQ, RC + 'render_quality\tquality=boost:4\tperformance=normal:1\n', RC + 'render_quality\tquality=fast:2\tperformance=normal:1\n',
                     RC + 'render_quality\tquality=boost:2\n', RC + 'render_quality\tquality=boost:2\tperformance=normal:1\tx=1\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(': render_cfg needs one render_quality row', out, rows)
        rc, out = header(RQ)
        self.assertNotEqual(rc, 0)
        self.assertIn(': render_quality needs a render_cfg row', out)

    def test_excluded_keys(self):
        for k, row in (('graphics_scale', 'graphics_scale\t1920x1080\t0\thandheld\n'), ('window_fn', 'window_fn\t0123456789abcdef0123456789abcdef\t0x10\t0x20\t1920x1080\n'),
                       ('res_levels', 'res_levels\t0123456789abcdef0123456789abcdef\t0x10\t4\t0x40:4\n')):
            rc, out = header(RC + RQ + row)
            self.assertNotEqual(rc, 0, k)
            self.assertIn(f': render_cfg and {k} are two levers for one setting: keep one', out, k)


class ResSteps(unittest.TestCase):   # res_steps (loader.c steps_apply): the header's row, the row check and the levers it excludes
    ROW = 'res_steps\t0123456789abcdef0123456789abcdef\t0x2948260\t21\t0x33ca84\t0x33caa8\t0x33ca8c\t0x2361c40\t0x28daa4c:6\t0x28daa64:6\n'

    def test_row(self):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + self.ROW)
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            h = (Path(d, ID) / 'game.h').read_text()
        self.assertIn('#define DM_GAME_RES_STEPS {{"0123456789abcdef0123456789abcdef", 0x2948260, 21, 0x33ca84, {0x33caa8, 0x33ca8c}, 0x2361c40, 2, {{0x28daa4c, 6}, {0x28daa64, 6}, {0, 0}, {0, 0}}}}', h)
        self.assertIn('#define DM_GAME_NRES_STEPS 1', h)

    def test_refused(self):
        for rows in (self.ROW.replace('\t21', '\t1'), self.ROW.replace(':6\t', ':9\t'), self.ROW.replace('\t0x33ca84', '')):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(': res_steps takes', out, rows)
        rc, out = header(self.ROW + 'window_fn\t0123456789abcdef0123456789abcdef\t0x10\t0x20\t1920x1080\n')
        self.assertNotEqual(rc, 0)
        self.assertIn(': res_steps and window_fn / res_levels / graphics_scale are two levers', out)


WT = ('window_table\t0123456789abcdef0123456789abcdef\t0x14eab3c\t2560x1440,3840x2160,3072x1728,2560x1440,1920x1080,1536x864,1280x720\ttop=1\tquality=2:1536x864'
      '\tperformance=4:1280x720\tdlss=0xfbb4b0:7,3:0xfb8e84\tdefault=on\n')


class WindowTable(unittest.TestCase):   # window_table (loader.c window_table_apply, window_table.h): the row, its checks and the keys it excludes; lines only with a row
    def macros(self, rows):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return [ln for ln in (Path(d, ID) / 'game.h').read_text().splitlines() if 'WINDOW_TABLE' in ln]

    def test_row(self):
        self.assertEqual(self.macros(WT), ['#define DM_GAME_WINDOW_TABLE {{"0123456789abcdef0123456789abcdef", 0x14eab3c, 7, {2560, 3840, 3072, 2560, 1920, 1536, 1280, 0}, '
                                           '{1440, 2160, 1728, 1440, 1080, 864, 720, 0}, 1, 2, 4, 1536, 864, 1280, 720, 0xfbb4b0, 7, 3, 0xfb8e84, 1}}', '#define DM_GAME_NWINDOW_TABLE 1'])
        # no DLSS lever, off by default
        self.assertIn('1280, 720, 0xfbb4b0, 7, 7, 0xfb8e84, 1}}', self.macros(WT.replace(':7,3:', ':7:'))[0])   # one index
        self.assertIn('1280, 720, 0, 0, 0, 0, 0}}', self.macros(WT.replace('\tdlss=0xfbb4b0:7,3:0xfb8e84', '').replace('default=on', 'default=off'))[0])

    def test_none(self):
        self.assertEqual(self.macros(''), [])   # every other game's header is unchanged

    def test_shipped(self):   # the one profile with the row: Xenoblade Chronicles 3 - Nintendo Switch 2 Edition; every other shipped game's header is unchanged
        sys.path.insert(0, str(REPO / 'dm/games'))
        import game
        on = [p.parent.name for p in sorted((REPO / 'dm/games').glob('*/game.tsv')) if game.load(p.parent.name).values('window_table')]
        self.assertEqual(on, ['040074F013262001'])
        g = game.load('040074F013262001')
        self.assertEqual(len(g.values('window_table')), 1)
        self.assertEqual(g.get('graphics_scale', ''), '')
        self.assertEqual(g.get('android_window', ''), '')   # the quality rows take no Game resolution default (Prefs.render: an unset Resolution is the row's default)
        row = g.values('window_table')[0]
        self.assertIn('res=720,864,1080,1440,1800', row)
        self.assertEqual([x for x in row if x[:1] == 'q' and x[1:2].isdigit()], ['q7=6/12@67', 'q3=8/12@50', 'q0=10/12@40'])
        self.assertEqual([x for x in row if x[:1] == 'r' and x[1:2].isdigit()], ['r100=7,3', 'r75=7,3', 'r67=3'])
        self.assertNotIn('dlss', ' '.join(row))

    def test_slot_rows(self):   # the slot form: q<idx>=<num>/<den>@<slot>, r<slot>=<idx>,…[%<pct>] (window_table.h fr, wtab_slot_pick; Profile.wtPick)
        base = WT.replace('\tdlss=0xfbb4b0:7,3:0xfb8e84', '\tres=720,864,1080,1440,1800\tq7=6/12@67\tq3=8/12@50\tq0=10/12@40'
                          '\tr100=7,3\tr75=7,3\tr67=3\tdisp=on')
        rng = 'dlss_input_range\t4\t1\n'
        self.assertIn('1280, 720, 0, 0, 0, 0, 1, 3, {{7, 6, 12, 67}, {3, 8, 12, 50}, {0, 10, 12, 40}}, 5, {720, 864, 1080, 1440, 1800}, 1, '
                      '3, {{100, 100, 2, {7, 3, 0, 0}}, {75, 75, 2, {7, 3, 0, 0}}, {67, 67, 1, {3, 0, 0, 0}}}}}', self.macros(base + rng)[0])
        self.assertIn('{{100, 95, 2, {7, 3, 0, 0}}', self.macros(base.replace('r100=7,3', 'r100=7,3%95') + rng)[0])   # Native at 95 % (labelled Quality 95 %)
        self.assertIn('{{7, 6, 12, 67}, {0, 10, 12, 40}}, 2, {720, 1080}, 0}}',
                      self.macros(WT.replace('\tdlss=0xfbb4b0:7,3:0xfb8e84', '\tres=720,1080\tq7=6/12@67\tq0=10/12@40'))[0])   # slots without r tokens
        for bad in (base.replace('q3=8/12@50', 'q3=8/12'),             # the slot form: every q row names its slot
                    base.replace('q3=8/12@50', 'q3=8/12@67'),          # two rows, one slot
                    base.replace('q3=8/12@50', 'q3=8/12@0'),           # slot 1..100
                    base.replace('r67=3', 'r67=3\tr67=7'),             # two r tokens, one slot (a repeated key)
                    base.replace('r75=7,3', 'r75=7,7'),                # a repeated index
                    base.replace('r75=7,3', 'r75=7,3%50'),             # pct 51..100
                    base.replace('r75=7,3', 'r75=7,3%101'),
                    base.replace('r75=7,3', 'r75=7,3,0,1,2'),          # up to 4 indices
                    base.replace('r75=7,3', 'r75=a'),
                    base.replace('q0=10/12@40', 'q0=10/12@40!'),       # no data-only suffix
                    base.replace('\tr100=7,3', '\tr100=7,3\tr90=7\tr80=7'),   # up to 4 r tokens
                    WT.replace('\tdefault=on', '\tr100=7\tdefault=on'),   # r tokens need quality rows
                    base.replace('\tdisp=on', '\txx=1\tdisp=on')):   # an unknown token
            rc, out = header(bad + rng)
            self.assertNotEqual(rc, 0, bad)
            self.assertIn('window_table', out, bad)
        # a candidate the loader would admit whose index at the game's 1/3 is no valid row (no fallback): idx 4 (6/10) at 1080p, crop 3200x1800, has a pick, but at 1/3
        # its DRS level 4 render (800) is below the DLSS range of lower divisor 2 (960)
        rc, out = header(base.replace('r75=7,3', 'r75=4') + 'dlss_input_range\t2\t1\n')
        self.assertNotEqual(rc, 0)
        self.assertIn('no valid row at the game', out)

    def test_quality_rows(self):
        rows = WT.replace('\tdlss=0xfbb4b0:7,3:0xfb8e84', '\tres=720,864,1080\tq7=6/12\tq0=10/12\tdisp=on')
        self.assertIn('1280, 720, 0, 0, 0, 0, 1, 2, {{7, 6, 12}, {0, 10, 12}}, 3, {720, 864, 1080}, 1}}', self.macros(rows)[0])
        for bad in (rows.replace('\tres=720,864,1080', ''), rows.replace('res=720,864,1080', 'res=1080,720'), rows.replace('res=720', 'res=721'),
                    rows.replace('q0=10/12', 'q0=12/10'), rows.replace('disp=on', 'disp=maybe'), rows.replace('\tdefault=on', '\tdlss=0xfbb4b0:7,3:0xfb8e84\tdefault=on')):
            rc, out = header(bad)
            self.assertNotEqual(rc, 0, bad)
            self.assertIn('window_table', out, bad)

    def test_rejected_rows(self):
        bad = [WT.replace('0x14eab3c', '0x14eab3d'),                        # not a multiple of 4
               WT.replace('top=1', 'top=2'),                                # the same entry as quality
               WT.replace('top=1', 'top=0'),                                # not the largest
               WT.replace('quality=2:1536x864', 'quality=2:1536x860'),     # not 16:9
               WT.replace('3072x1728', '3072x1720'),                       # an entry not 16:9
               WT.replace('default=on', 'default=yes'),
               WT.replace('\tdefault=on', ''),
               WT.replace('dlss=0xfbb4b0:7,3:0xfb8e84', 'dlss=0xfbb4b0:7'),          # no padding
               WT.replace(':7,3:', ':7,32:'),                               # an index above 31
               WT.replace(':0xfb8e84', ':0xfb8e86'),
               WT.replace('top=1', 'top=9'),
               WT + WT,
               WT.replace('0123456789abcdef', 'xyz', 1)]
        for rows in bad:
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('window_table', out, rows)

    def test_excluded_keys(self):
        for k, row in (('graphics_scale', 'graphics_scale\t1920x1080\t0\thandheld\n'), ('window_fn', 'window_fn\t0123456789abcdef0123456789abcdef\t0x10\t0x20\t1920x1080\n'),
                       ('res_levels', 'res_levels\t0123456789abcdef0123456789abcdef\t0x10\t4\t0x40:4\n'), ('render_cfg', RC + RQ)):
            rc, out = header(WT + row)
            self.assertNotEqual(rc, 0, k)
            self.assertIn('are two levers for one setting: keep one', out, k)


RP = 'rt_pool\t0123456789abcdef0123456789abcdef\tmain\t0x646f88\t52a7e009\t1008\t1536=1920x1080\t2048=2560x1440\tout_h=1440\n'
LR = 'low_ram_place_part_mb\t256\n'


class RtPool(unittest.TestCase):   # rt_pool (loader.c rt_pool_apply, rt_pool.h): the row, its word check and what it needs (render_cfg of the build, a low-RAM key)
    def macros(self, rows):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return [ln for ln in (Path(d, ID) / 'game.h').read_text().splitlines() if 'RT_POOL' in ln]

    def test_row(self):
        self.assertEqual(self.macros(RC + RQ + LR + RP), ['#define DM_GAME_RT_POOL {{"0123456789abcdef0123456789abcdef", "main", 0x646f88, 0x52a7e009u, 1008, 2, {1536, 2048}, '
                                                          '{1920, 2560}, {1080, 1440}, 1440}}', '#define DM_GAME_NRT_POOL 1'])
        self.assertEqual(self.macros(RC + RQ + LR + RP.replace('2048=', '4095=')).count('#define DM_GAME_NRT_POOL 1'), 1)
        # one larger size, no out_h; four sizes; the same max_render twice
        self.assertEqual(self.macros(RC + RQ + LR + RP.replace('\t2048=2560x1440\tout_h=1440', ''))[0],
                         '#define DM_GAME_RT_POOL {{"0123456789abcdef0123456789abcdef", "main", 0x646f88, 0x52a7e009u, 1008, 1, {1536}, {1920}, {1080}, 0}}')
        self.assertIn('1008, 4, {1100, 1536, 2048, 3000}, {1280, 1920, 2560, 2560}, {720, 1080, 1440, 1440}, 1440}}',
                      self.macros(RC + RQ + LR + RP.replace('\t1536=', '\t1100=1280x720\t1536=').replace('\tout_h', '\t3000=2560x1440\tout_h'))[0])

    def test_none(self):
        self.assertEqual(self.macros(''), ['#define DM_GAME_RT_POOL {{"", "", 0, 0, 0, 0, {0}, {0}, {0}, 0}}', '#define DM_GAME_NRT_POOL 0'])

    def test_rejected_rows(self):
        bad = [RP.replace('52a7e009', '52a7e00'),             # not 8 hex
               RP.replace('52a7e009', '52ac0009'),            # the word's immediate is not the game's own size
               RP.replace('52a7e009', 'd2a7e009'),            # movz x: not the w form
               RP.replace('52a7e009', '52807e09'),            # no lsl #16
               RP.replace('\t1536=', '\t1008='),             # not larger
               RP.replace('\t2048=', '\t1536='),             # not ascending
               RP.replace('\t2048=', '\t4096='),             # past movz w, lsl #16
               RP.replace('2560x1440', '1600x900'),             # a max_render smaller than the one before
               RP.replace('\t1536=1920x1080\t2048=2560x1440', ''),   # no larger size
               RP.replace('\tout_h=1440', '\t2100=2560x1440\t2200=2560x1440\t2300=2560x1440\tout_h=1440'),   # five
               RP.replace('\tout_h=1440', '\tout_h=x'),
               RP.replace('\tout_h=1440', '\tout_h=1440\tout_h=1080'),
               RP.replace('\t2048=2560x1440\tout_h=1440', '\tout_h=1440\t2048=2560x1440'),   # out_h before a size
               RP.replace('0x646f88', '0x646f8a'),            # not a word
               RP.replace('0x646f88', '646f88'),
               RP.replace('\tmain\t', '\tsdk\t'),             # not a module of the profile
               RP.replace('1536=1920x1080', '1536=1920'),
               RP.replace('1536=1920x1080', '1536'),
               RP.replace('1536=1920x1080', 'max_render=1920x1080'),
               RP.replace('0123456789abcdef', 'xyz', 1)]
        for rows in bad:
            rc, out = header(RC + RQ + LR + rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(': rt_pool takes <build ID (32 hex)> <module>', out, rows)

    def test_needs(self):
        rc, out = header(LR + RP)
        self.assertNotEqual(rc, 0)
        self.assertIn(': rt_pool needs a render_cfg row of the same main build', out)
        rc, out = header(RC.replace('0123456789abcdef', 'fedcba9876543210', 1) + RQ + LR + RP)
        self.assertNotEqual(rc, 0)
        self.assertIn(': rt_pool needs a render_cfg row of the same main build', out)
        rc, out = header(RC + RQ + LR + RP.replace('1536=1920x1080', '1536=1280x540'))
        self.assertNotEqual(rc, 0)
        self.assertIn(": rt_pool max_render must be at least render_cfg's 1280x720", out)
        rc, out = header(RC + RQ + RP)
        self.assertNotEqual(rc, 0)
        self.assertIn(': rt_pool needs a low-RAM key', out)
        rc, out = header(RC + RQ + LR + RP + RP)
        self.assertNotEqual(rc, 0)
        self.assertIn(': rt_pool: one row per build and module', out)


class LowRam(unittest.TestCase):
    def macros(self, rows, tsv=TSV):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(tsv + rows)
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            h = (Path(d, ID) / 'game.h').read_text()
        return [ln for ln in h.splitlines() if 'LOW_RAM' in ln]

    def test_unset_is_zero(self):
        self.assertEqual(self.macros(''), ['#define DM_GAME_LOW_RAM_PLACE_PART_MB 0', '#define DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB 0', '#define DM_GAME_LOW_RAM_APP_POOL_MB 0'])

    def test_valid(self):
        self.assertEqual(self.macros('low_ram_place_part_mb\t256\nlow_ram_img_cache_max_mb\t1024\n'),
                         ['#define DM_GAME_LOW_RAM_PLACE_PART_MB 256', '#define DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB 1024', '#define DM_GAME_LOW_RAM_APP_POOL_MB 0'])
        for rows in ('low_ram_place_part_mb\t16\n', 'low_ram_place_part_mb\t0\n', 'low_ram_img_cache_max_mb\t512\n', 'low_ram_img_cache_max_mb\t65536\n'):
            self.assertEqual(header(rows), (0, ''), rows)

    def test_rejected(self):
        for rows, msg in (('low_ram_place_part_mb\t8\n', 'low_ram_place_part_mb must be'), ('low_ram_place_part_mb\t0x100\n', 'low_ram_place_part_mb must be'),
                          ('low_ram_place_part_mb\t-1\n', 'low_ram_place_part_mb must be'), ('low_ram_img_cache_max_mb\t256\n', 'low_ram_img_cache_max_mb must be'),
                          ('low_ram_img_cache_max_mb\t1 GB\n', 'low_ram_img_cache_max_mb must be'), ('low_ram_img_cache_max_mb\t70000\n', 'low_ram_img_cache_max_mb must be')):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(msg, out, rows)

    def test_low_ram_tex_soft(self):
        for value, flag in [('on', 1), ('off', 0)]:
            self.assertIn(f'#define DM_GAME_LOW_RAM_TEX_SOFT {flag}', self.macros(f'low_ram_tex_soft\t{value}\n'))
        rc, out = header('low_ram_tex_soft\tyes\n')
        self.assertNotEqual(rc, 0)
        self.assertIn('low_ram_tex_soft must be on or off', out)

    def test_addr_noplace(self):   # on / off only (vka_mem.c mtl_addr_noplace); it counts as a low-RAM key for the device line (vka_tex.c vka_low_ram)
        self.assertEqual(self.macros('low_ram_addr_noplace\ton\n')[0], '#define DM_GAME_LOW_RAM_ADDR_NOPLACE 1')
        self.assertEqual(self.macros('low_ram_addr_noplace\toff\n')[0], '#define DM_GAME_LOW_RAM_ADDR_NOPLACE 0')
        self.assertNotIn('#define DM_GAME_LOW_RAM_ADDR_NOPLACE 0', self.macros(''))   # no key, no line: other games' headers unchanged
        for rows in ('low_ram_addr_noplace\t1\n', 'low_ram_addr_noplace\tyes\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('low_ram_addr_noplace must be on or off', out, rows)

    def test_app_pool(self):   # a 9 GiB app_pool (9216 MiB), as Fire Emblem Fortune's Weave's
        big = TSV.replace('app_pool\t0x100000', 'app_pool\t0x240000000')
        self.assertEqual(self.macros('low_ram_app_pool_mb\t5632\n', big)[-1], '#define DM_GAME_LOW_RAM_APP_POOL_MB 5632')
        for rows in ('low_ram_app_pool_mb\t0\n', 'low_ram_app_pool_mb\t1024\n', 'low_ram_app_pool_mb\t9215\n'):
            self.assertEqual(self.macros(rows, big)[-1].split()[-1], rows.split()[-1], rows)
        with tempfile.TemporaryDirectory() as d:
            for rows in ('low_ram_app_pool_mb\t1023\n', 'low_ram_app_pool_mb\t9216\n', 'low_ram_app_pool_mb\t10000\n', 'low_ram_app_pool_mb\t0x1600\n', 'low_ram_app_pool_mb\t-1\n'):
                Path(d, ID).mkdir(exist_ok=True)
                (Path(d, ID) / 'game.tsv').write_text(big + rows)
                r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
                self.assertNotEqual(r.returncode, 0, rows)
                self.assertIn('low_ram_app_pool_mb must be', r.stderr + r.stdout, rows)
        rc, out = header('low_ram_app_pool_mb\t1024\n')   # the synthetic profile's 1 MiB pool leaves no value
        self.assertNotEqual(rc, 0)
        self.assertIn("below the profile's app_pool (1 MiB)", out)


class FrameGen(unittest.TestCase):   # the fg_* rows (the motion-vector frame generator, vka_fgprof.c): one value a row, each checked; none of them, no lines
    PRE, LAY = 'fg_ui_pre\t4e9941d610533734\n', 'fg_ui_layer\tc478e7c70173f0b8\n'

    def text(self, rows):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
            out = Path(d, ID) / 'game.h'
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(out)], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            return r.returncode, (r.stderr + r.stdout).strip(), out.read_text() if out.exists() else ''

    def test_none_no_lines(self):
        rc, out, h = self.text('')
        self.assertEqual((rc, out), (0, ''))
        self.assertNotIn('DM_GAME_FG_', h)

    def test_valid(self):
        rc, out, h = self.text('dlss_standin\t1\nfg_mv\ton\n' + self.PRE + self.LAY + 'fg_feature\tuiflow\nfg_feature\tuigate\nfg_feature\tcut\n'
                               'fg_tune\tratio\t0.05\nfg_tune\tcut_mv\t0.220848056537\n')
        self.assertEqual((rc, out), (0, ''))
        for line in ('#define DM_GAME_FG_MV 1', '#define DM_GAME_FG_UI_PRE 0x4e9941d610533734ull', '#define DM_GAME_FG_UI_LAYER 0xc478e7c70173f0b8ull',
                     '#define DM_GAME_FG_FEATURES 0x43', '#define DM_GAME_FG_TUNE_RATIO 0.05', '#define DM_GAME_FG_TUNE_CUT_MV 0.220848056537'):
            self.assertIn(line, h)

    def test_ui_rules(self):   # the three UI-flow rules of the motion-vector gate: bits 7, 8, 9
        rc, out, h = self.text('dlss_standin\t1\nfg_mv\ton\n' + self.PRE + self.LAY + 'fg_feature\tuiflow\nfg_feature\tuigate\nfg_feature\tuipick\nfg_feature\tuicons\n'
                               'fg_feature\tuismall\n')
        self.assertEqual((rc, out), (0, ''))
        self.assertIn('#define DM_GAME_FG_FEATURES 0x383', h)

    def test_bothu_rules(self):   # the both-occluded blend (bit 13) and its one-side spill rule (bit 14); without their rows both bits are clear
        rc, out, h = self.text('fg_feature\tbothfar\nfg_feature\tbothu\nfg_feature\tonespill\n')
        self.assertEqual((rc, out), (0, ''))
        self.assertIn('#define DM_GAME_FG_FEATURES 0x6010', h)
        rc, out, h = self.text('fg_feature\tbothfar\n')
        self.assertEqual((rc, out), (0, ''))
        self.assertIn('#define DM_GAME_FG_FEATURES 0x10', h)

    def test_ui_src_ndsr(self):   # fg_ui_src ndsr / fg_ui_alpha 1: their lines only with their rows (no line for keys / 0, so other headers are unchanged)
        rc, out, h = self.text('dlss_standin\t1\nfg_mv\ton\nfg_ui_src\tndsr\nfg_ui_alpha\t1\n')
        self.assertEqual((rc, out), (0, ''))
        for line in ('#define DM_GAME_FG_MV 1', '#define DM_GAME_FG_UI_PRE 0x0ull', '#define DM_GAME_FG_UI_SRC 1', '#define DM_GAME_FG_UI_ALPHA 1'):
            self.assertIn(line, h)
        rc, out, h = self.text('dlss_standin\t1\nfg_mv\ton\nfg_ui_src\tkeys\nfg_ui_alpha\t0\n')
        self.assertEqual((rc, out), (0, ''))
        self.assertNotIn('DM_GAME_FG_UI_SRC', h)
        self.assertNotIn('DM_GAME_FG_UI_ALPHA', h)

    def test_fefw_profile(self):   # the game's rows are what the engine ran on before they moved out of the code
        sys.path.insert(0, str(REPO / 'dm/games'))
        import game
        h = '\n'.join(game.fg_rows(game.load('04007EF01F8AE000')))
        for line in ('DM_GAME_FG_MV 1', 'DM_GAME_FG_UI_PRE 0x4e9941d610533734ull', 'DM_GAME_FG_UI_LAYER 0xc478e7c70173f0b8ull', 'DM_GAME_FG_FEATURES 0x7fdf'):
            self.assertIn(line, h)

    def test_rejected(self):
        for rows, msg in (('fg_mv\ton\n', 'needs dlss_standin 1'), ('fg_mv\tyes\n', 'fg_mv must be on or off'), ('fg_repeat\tx\n', 'unknown frame generation key'),
                          (self.PRE, 'go together'), ('fg_ui_pre\t4E9941D610533734\n' + self.LAY, 'fg_ui_pre takes one fragment shader key'),
                          (self.PRE + self.LAY + 'fg_ui_blend\ttransmittance\n', 'unknown frame generation key'), ('fg_feature\tuiflow,static\n', 'fg_feature takes one of'),
                          ('fg_feature\tuiflow\n', 'need the UI layer'), (self.PRE + self.LAY + 'fg_feature\tuigate\n', 'uigate is a rule of uiflow'),
                          (self.PRE + self.LAY + 'fg_feature\tuiflow\nfg_feature\tuipick\n', 'uipick is a rule of uigate'),
                          (self.PRE + self.LAY + 'fg_feature\tuiflow\nfg_feature\tuismall\n', 'uismall is a rule of uigate'),
                          ('fg_feature\tstaticz\n', 'staticz is a rule of static'), ('fg_feature\tstfix\n', 'stfix is a rule of static'), ('fg_feature\tonespill\n', 'onespill is a rule of bothu'), ('fg_feature\tcut\nfg_feature\tcut\n', 'cut twice'),
                          ('fg_tune\tratio=0.05\n', 'fg_tune takes <name> <value>'), ('fg_tune\tfill\t7\n', 'fg_tune fill takes a whole number from 0 to 6'),
                          ('fg_ui_src\twindow\n', 'fg_ui_src must be keys or ndsr'), ('fg_ui_src\tndsr\n' + self.PRE + self.LAY, 'no fg_ui_pre / fg_ui_layer rows'),
                          ('fg_ui_alpha\t2\nfg_ui_src\tndsr\n', 'fg_ui_alpha must be 0 or 1'), ('fg_ui_alpha\t1\n', 'needs fg_ui_src ndsr'), ('fg_ui_src\tndsr\nfg_ui_src\tkeys\n', 'one row at most'),
                          ('fg_tune\tuisinteg\t1\n', '(0 or 2)'), ('fg_tune\ttol\t40\nfg_tune\ttol\t41\n', 'fg_tune tol twice'), ('fg_mv\ton\nfg_mv\toff\n', 'one row at most')):
            rc, out, _ = self.text(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn(msg, out, rows)

    def test_tune_canonical(self):   # the parsed value, never the row's spelling: 08 is no C literal, 010 is octal 8
        for name, text, line in (('uisr', '08', 'UISR 8'), ('uisr', '010', 'UISR 10'), ('fill', '06', 'FILL 6'), ('uisinteg', '02', 'UISINTEG 2'),
                                 ('tol', '040', 'TOL 40.0'), ('cut_res', '012', 'CUT_RES 12.0'), ('ratio', '00.05', 'RATIO 0.05'), ('edge', '01.50', 'EDGE 1.5')):
            rc, out, h = self.text(f'fg_tune\t{name}\t{text}\n')
            self.assertEqual((rc, out), (0, ''), text)
            self.assertIn(f'#define DM_GAME_FG_TUNE_{line}\n', h, text)

    def test_tune_ascii_digits(self):   # Arabic-Indic or full-width digits pass \d and float() but are no C literal
        for name, text in (('uisr', '\u0665'), ('uisr', '\uff15'), ('tol', '4\u0660'), ('ratio', '0.\u0660\u0665')):
            rc, out, _ = self.text(f'fg_tune\t{name}\t{text}\n')
            self.assertNotEqual(rc, 0, text)
            self.assertIn(f'fg_tune {name} takes', out, text)


class SkipLayers(unittest.TestCase):   # skip_layers (DM_VK_SKIP_FS through the launcher's Speedhack): keys found to be visible elsewhere stay out
    def test_oot_castle_town_material_out(self):
        sys.path.insert(0, str(REPO / 'dm/games')); sys.path.insert(0, str(REPO / 'dm/tools'))
        import game
        keys = [k for row in game.load('0400486024DEC000').values('skip_layers') for v in row for k in v.split(',')]
        # 5684f5e658eda176 is a lit material in Castle Town that nothing covers: dropped, it left white-green glowing slabs (docs/reference/rendering.md
        # "Hidden layers that are not hidden everywhere")
        self.assertNotIn('5684f5e658eda176', keys)
        self.assertTrue(all(len(k) == 16 and int(k, 16) >= 0 for k in keys))
class UeSet(unittest.TestCase):   # ue_set (hle_uecvar.c dm_ue_set_tick): rows of a name ue_cvar.py finds, a number, an optional switch; REFS marked
    def test_rows(self):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + 'ue_set\tr.TranslucencyLightingVolumeDim\t16\tDM_UE_LIGHT_VOLUME_16\nue_set\tr.StaticMeshLODDistanceScale\t3.0\n')
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn('#define DM_GAME_UE_SET {{"r.TranslucencyLightingVolumeDim", "16", "DM_UE_LIGHT_VOLUME_16", 1}, {"r.StaticMeshLODDistanceScale", "3.0", "", 0}}',
                          (Path(d, ID) / 'game.h').read_text())

    def test_without_rows(self):   # no table at all: the host's tick does nothing
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV)
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertNotIn('DM_GAME_UE_SET', (Path(d, ID) / 'game.h').read_text())

    def test_rejected(self):
        for rows in ('ue_set\tr.Unknown\t1\n', 'ue_set\tr.StaticMeshLODDistanceScale\tthree\n', 'ue_set\tr.StaticMeshLODDistanceScale\t3.0\tlower_case\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('ue_set takes', out, rows)


class ShaderCovers(unittest.TestCase):
    BASE = ('build\tv0\t1.0.0\tmain=' + 'a' * 32 + '\n'
            'build\tv65536\t1.1.0\tmain=' + 'b' * 32 + '\n'
            'shader_versions\tv0\n')

    def test_valid_shader_covers(self):
        rc, out = header(self.BASE + 'shader_covers\tv65536\n')
        self.assertEqual((rc, out), (0, ''))

    def test_rejected_shader_covers(self):
        rc, out = header(self.BASE + 'shader_covers\tv131072\n')
        self.assertNotEqual(rc, 0)
        self.assertIn('shader_covers names unregistered build(s): v131072', out)
        rc, out = header(self.BASE + 'shader_covers\tv0\n')
        self.assertNotEqual(rc, 0)
        self.assertIn('shader_covers repeats shader_versions: v0', out)

    def test_repository_profiles_shader_coverage_keys_are_valid(self):
        sys.path.insert(0, str(REPO / 'dm/games'))
        import game
        for d in sorted((REPO / 'dm/games').iterdir()):
            if not (d / 'game.tsv').is_file(): continue
            g = game.Game(d)
            builds, sv, cov = g.builds(), g.words('shader_versions', ''), g.words('shader_covers', '')
            self.assertTrue(sv, f'{g.id}: missing shader_versions')
            for v in sv:
                self.assertIn(v, builds, f'{g.id}: shader_versions {v} is not a registered build')
            for v in cov:
                self.assertIn(v, builds, f'{g.id}: shader_covers {v} is not a registered build')
                self.assertNotIn(v, sv, f'{g.id}: shader_covers repeats shader_versions {v}')


class PlaceCoalescePct(unittest.TestCase):   # place_coalesce_pct (vka_mem.c coalesce_pressure): a percentage, -1 when unset (the host's default)
    def test_rows(self):
        for rows, want in (('', '-1'), ('place_coalesce_pct\t0\n', '0'), ('place_coalesce_pct\t75\n', '75')):
            with tempfile.TemporaryDirectory() as d:
                Path(d, ID).mkdir()
                (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
                r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('#define DM_GAME_PLACE_COALESCE_PCT ' + want + '\n', (Path(d, ID) / 'game.h').read_text())

    def test_rejected(self):
        for rows in ('place_coalesce_pct\t-1\n', 'place_coalesce_pct\t101\n', 'place_coalesce_pct\tmost\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('place_coalesce_pct must be', out, rows)


class DlssInputRange(unittest.TestCase):   # dlss_input_range (hle_nvn.c, nvn_dlss_range.h): <lower divisor> <upper divisor>, 1 <= upper <= lower <= 16; no lines when unset
    def test_rows(self):
        for rows, want in (('', None), ('dlss_input_range\t3\t1\n', ('3', '1')), ('dlss_input_range\t2\t2\n', ('2', '2')), ('dlss_input_range\t16\t1\n', ('16', '1'))):
            with tempfile.TemporaryDirectory() as d:
                Path(d, ID).mkdir()
                (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
                r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                h = (Path(d, ID) / 'game.h').read_text()
                if not want:
                    self.assertNotIn('DM_GAME_DLSS_INPUT_', h)   # no key, no lines: the host's defaults (0 0), other games' headers unchanged
                    continue
                self.assertIn('#define DM_GAME_DLSS_INPUT_LOWER_DIV ' + want[0] + '\n', h, rows)
                self.assertIn('#define DM_GAME_DLSS_INPUT_UPPER_DIV ' + want[1] + '\n', h, rows)

    def test_rejected(self):
        for rows in ('dlss_input_range\t3\n', 'dlss_input_range\t1\t3\n', 'dlss_input_range\t0\t0\n', 'dlss_input_range\t17\t1\n', 'dlss_input_range\t3\t1\t1\n',
                     'dlss_input_range\twide\n', 'dlss_input_range\t3\t-1\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('dlss_input_range takes', out, rows)

    def test_xc3(self):   # Xenoblade Chronicles 3 - Nintendo Switch 2 Edition: output/4 to output
        on = sorted(p.parent.name for p in (REPO / 'dm/games').glob('*/game.tsv') if re.search(r'^dlss_input_range\t', p.read_text(encoding='utf-8'), re.M))
        self.assertIn('040074F013262001', on)
        sys.path.insert(0, str(REPO / 'dm/games')); import game
        self.assertEqual(game.load('040074F013262001').words('dlss_input_range', ''), ['4', '1'])


class PlacePartMb(unittest.TestCase):   # place_part_mb (vka_mem.c part_min, vka_lowram.h vklr_part_mb): MiB on any device, 0 when unset
    def test_rows(self):
        for rows, want in (('', None), ('place_part_mb\t0\n', '0'), ('place_part_mb\t16\n', '16'), ('place_part_mb\t32\n', '32'), ('place_part_mb\t65536\n', '65536'),
                           ('place_part_mb\t32\nlow_ram_place_part_mb\t256\n', '32')):
            with tempfile.TemporaryDirectory() as d:
                Path(d, ID).mkdir()
                (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
                r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                h = (Path(d, ID) / 'game.h').read_text()
                if want is None: self.assertNotIn('DM_GAME_PLACE_PART_MB', h)   # no key, no line (vka_mem.c: 0, not set): other games' headers unchanged
                else: self.assertIn('#define DM_GAME_PLACE_PART_MB ' + want + '\n', h, rows)

    def test_rejected(self):
        for rows in ('place_part_mb\t8\n', 'place_part_mb\t70000\n', 'place_part_mb\t-1\n', 'place_part_mb\t0x20\n', 'place_part_mb\t32 MB\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('place_part_mb must be', out, rows)


class TiledWbTarget(unittest.TestCase):   # tiled_wb_target (vka_tex.c g_twb_tgt, DM_VK_TILED_WB_TARGET's default 1): four lines only with the row
    text = FrameGen.text

    def test_rows(self):
        rc, out, h = self.text('tiled_wb_target\t320x180\t0x25\t0x4\n')
        self.assertEqual((rc, out), (0, ''))
        for line in ('W 320', 'H 180', 'FORMAT 0x25', 'FLAGS 0x4'): self.assertIn(f'#define DM_GAME_TWB_TARGET_{line}\n', h)
        rc, out, h = self.text('tiled_wb_target\t1280x720\t0x3f\t0xc\n')
        self.assertEqual((rc, out), (0, ''))
        self.assertIn('#define DM_GAME_TWB_TARGET_FLAGS 0xc\n', h)
        rc, out, h = self.text('')
        self.assertEqual((rc, out), (0, ''))
        self.assertNotIn('DM_GAME_TWB_TARGET', h)
        for rows in ('tiled_wb_target\t1281x180\t0x25\t0x4\n', 'tiled_wb_target\t320x721\t0x25\t0x4\n', 'tiled_wb_target\t0x180\t0x25\t0x4\n',
                     'tiled_wb_target\t320x180\t25\t0x4\n', 'tiled_wb_target\t320x180\t0x0\t0x4\n', 'tiled_wb_target\t320x180\t0x25\n',
                     'tiled_wb_target\t320x180\t0x25\t0x14\n', 'tiled_wb_target\t320x180\t0x25\t0x24\n', 'tiled_wb_target\t320x180\t0x25\t0x44\n',
                     'tiled_wb_target\t320x180\t0x25\t0x4\ntiled_wb_target\t320x180\t0x25\t0x4\n'):
            rc, out, _ = self.text(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('tiled_wb_target: one row', out, rows)

    def test_shipped(self):   # Xenoblade Chronicles 3 - Nintendo Switch 2 Edition: the save thumbnail (320x180, format 0x25, IMAGE only); every other shipped game none (its header unchanged)
        sys.path.insert(0, str(REPO / 'dm/games'))
        import game
        self.assertEqual(game.twb_rows(game.load('040074F013262001')), ['#define DM_GAME_TWB_TARGET_W 320', '#define DM_GAME_TWB_TARGET_H 180',
                                                                        '#define DM_GAME_TWB_TARGET_FORMAT 0x25', '#define DM_GAME_TWB_TARGET_FLAGS 0x4'])
        for p in sorted((REPO / 'dm/games').glob('*/game.tsv')):
            if p.parent.name != '040074F013262001': self.assertEqual(game.twb_rows(game.load(p.parent.name)), [], p.parent.name)
        src = (REPO / 'dm/gfx/vk_android').glob('*.c')   # one read; its default is 1 only with the row
        reads = [l for p in src for l in p.read_text(encoding='utf-8').splitlines() if 'VKA_ENV("DM_VK_TILED_WB_TARGET"' in l]
        self.assertEqual(len(reads), 1)
        self.assertIn('.w ? 1 : 0)', reads[0])


class XfbGs(unittest.TestCase):   # xfb_gs (vka_tf.c): on or off (the default); no line when unset
    def test_rows(self):
        for rows, want in (('', None), ('xfb_gs\ton\n', '1'), ('xfb_gs\toff\n', '0')):
            with tempfile.TemporaryDirectory() as d:
                Path(d, ID).mkdir()
                (Path(d, ID) / 'game.tsv').write_text(TSV + rows)
                r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                h = (Path(d, ID) / 'game.h').read_text()
                if want is None: self.assertNotIn('DM_GAME_XFB_GS', h)   # no key, no line (vka_tf.c: off): other games' headers unchanged
                else: self.assertIn('#define DM_GAME_XFB_GS ' + want + '\n', h, rows)

    def test_rejected(self):
        for rows in ('xfb_gs\tyes\n', 'xfb_gs\tOn\n', 'xfb_gs\t1\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('xfb_gs must be', out, rows)

    def test_xc3(self):   # the one profile with the key on (Xenoblade Chronicles 3 - Nintendo Switch 2 Edition)
        on = sorted(p.parent.name for p in (REPO / 'dm/games').glob('*/game.tsv') if re.search(r'^xfb_gs\ton$', p.read_text(encoding='utf-8'), re.M))
        self.assertEqual(on, ['040074F013262001'])


class TiledWb(unittest.TestCase):   # tiled_wb (vka_tex.c tiled_wb_mode, DM_VK_TILED_WB's default 1): on or off (the default); no line when unset
    def test_rows(self):
        for rows, want in (('', None), ('tiled_wb\ton\n', '1'), ('tiled_wb\toff\n', '0')):
            with tempfile.TemporaryDirectory() as d:
                Path(d, ID).mkdir()
                (Path(d, ID) / 'game.tsv').write_text(TSV + rows)
                r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                h = (Path(d, ID) / 'game.h').read_text()
                if want is None: self.assertNotIn('#define DM_GAME_TILED_WB ', h)   # no key, no line (vka_tex.c: off): other games' headers unchanged
                else: self.assertIn('#define DM_GAME_TILED_WB ' + want + '\n', h, rows)

    def test_rejected(self):
        for rows in ('tiled_wb\tyes\n', 'tiled_wb\tOn\n', 'tiled_wb\t1\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('tiled_wb must be', out, rows)

    def test_reader(self):   # one reader of the switch, with the profile's default
        src = (REPO / 'dm/gfx/vk_android/vka_tex.c').read_text(encoding='utf-8')
        self.assertEqual(re.findall(r'VKA_ENV\("DM_VK_TILED_WB", ([^)]*)\)', src), ['DM_GAME_TILED_WB ? 1 : 2'])

    def test_totk(self):   # both editions of Tears of the Kingdom: the terrain tiles' normal maps, moved by the CPU after the GPU drew them
        on = sorted(p.parent.name for p in (REPO / 'dm/games').glob('*/game.tsv') if re.search(r'^tiled_wb\ton$', p.read_text(encoding='utf-8'), re.M))
        self.assertEqual(on, ['0100F2C0115B6000', '0400F2C0115B6001'])


class TurnipEnv(unittest.TestCase):   # turnip_env (vka_driver.c turnip_env): Mesa variables as NAME=value words, the header's string
    def macro(self, rows):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return [ln for ln in (Path(d, ID) / 'game.h').read_text().splitlines() if 'TURNIP_ENV' in ln]

    def test_rows(self):
        self.assertEqual(self.macro(''), ['#define DM_GAME_TURNIP_ENV ""'])
        self.assertEqual(self.macro('turnip_env\tFD_DEV_FEATURES=enable_tp_ubwc_flag_hint=1\n'), ['#define DM_GAME_TURNIP_ENV "FD_DEV_FEATURES=enable_tp_ubwc_flag_hint=1"'])
        self.assertEqual(self.macro('turnip_env\tTU_DEBUG=sysmem,nolrz  TU_AUTOTUNE_ALGO=profiled\n'), ['#define DM_GAME_TURNIP_ENV "TU_DEBUG=sysmem,nolrz TU_AUTOTUNE_ALGO=profiled"'])

    def test_rejected(self):
        for rows in ('turnip_env\tDM_VK_X=1\n', 'turnip_env\tTU_DEBUG\n', 'turnip_env\tTU_DEBUG=\n', 'turnip_env\tTU_DEBUG=a"b\n', 'turnip_env\tTU_DEBUG=a;b\n', 'turnip_env\ttu_debug=sysmem\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('turnip_env takes', out, rows)


class NdsrInput(unittest.TestCase):
    def test_network_formats(self):
        row = 'ndsr_input\t0123456789abcdef\t'
        valid = row + 'rgb10_sqrt\n'
        for rows in ('', valid, valid + 'ndsr_input\tfedcba9876543210\trgba_linear\n'):
            rc, out = header(rows)
            self.assertEqual(rc, 0, out)
        for rows in (valid * 2, row + 'linear\n', 'ndsr_input\t123\trgb10_sqrt\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0)
            self.assertIn('ndsr_input takes', out)


class VrsPasses(unittest.TestCase):   # vrs_passes (vka_draw.c vrs_pass): pass shapes, the header's string
    def macro(self, rows):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return [ln for ln in (Path(d, ID) / 'game.h').read_text().splitlines() if 'VRS_PASSES' in ln]

    def test_rows(self):
        self.assertEqual(self.macro(''), ['#define DM_GAME_VRS_PASSES ""'])
        self.assertEqual(self.macro('vrs_passes\tc0:97 d:130, c0:97\n'), ['#define DM_GAME_VRS_PASSES "c0:97 d:130,c0:97"'])
        self.assertEqual(self.macro('vrs_passes\tc0:97 c1:64 c2:44 d:130\n'), ['#define DM_GAME_VRS_PASSES "c0:97 c1:64 c2:44 d:130"'])

    def test_rejected(self):
        for rows in ('vrs_passes\tc0:97;d:130\n', 'vrs_passes\tc9:97\n', 'vrs_passes\td:130 c0:97\n', 'vrs_passes\tc0:97C\n', 'vrs_passes\tlight\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('vrs_passes takes', out, rows)


class UeLodScale(unittest.TestCase):   # ue_lod_scale (hle_uecvar.c dm_ue_lod_tick): a scale in [0, 16], the header's float
    def test_rows(self):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV + 'ue_lod_scale\t2\n')
            r = subprocess.run([sys.executable, str(GAME), 'header', ID, str(Path(d, ID) / 'game.h')], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn('#define DM_GAME_UE_LOD_SCALE 2.0f', (Path(d, ID) / 'game.h').read_text())

    def test_rejected(self):
        for rows in ('ue_lod_scale\t-1\n', 'ue_lod_scale\t17\n', 'ue_lod_scale\ttwo\n'):
            rc, out = header(rows)
            self.assertNotEqual(rc, 0, rows)
            self.assertIn('ue_lod_scale must be', out, rows)


if __name__ == '__main__':
    unittest.main()


class BuildModules(unittest.TestCase):
    """Versions of a game with different modules (Mario Kart World: the base game has main subsdk0 sdk, 1.8.0 main subsdk0 subsdk1 sdk): each build row's own modules, in the load order
    of modules, go into the header for the host (main.c profile_modules picks the row of main's build), `game.py modules` gives the same list for a folder of rewritten modules, and a
    module a row names that modules does not list stays unloaded (Hades' subsdk0 and subsdk1)"""
    ROWS = ('modules\tmain subsdk0 subsdk1 sdk\n'
            'build\tv0\t1.0.0\tmain=' + 'a' * 32 + '\tsubsdk0=' + 'b' * 32 + '\tsdk=' + 'c' * 32 + '\n'
            'build\tv917504\t1.8.0\tmain=' + 'd' * 32 + '\tsubsdk1=' + 'e' * 32 + '\tsubsdk0=' + 'f' * 32 + '\tsdk=' + '1' * 32 + '\n')

    def run_game(self, rows, *args):
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir()
            (Path(d, ID) / 'game.tsv').write_text(TSV.replace('modules\tmain\n', '') + rows)
            args = [a.replace('{d}', d) for a in args]
            mods = Path(d, 'patched'); mods.mkdir()
            (mods / 'main.fixups.tsv').write_text('# PATCH_OFF\t0x1000\n# BUILD_ID\t' + 'd' * 32 + '\n')
            r = subprocess.run([sys.executable, str(GAME), *args], env={**os.environ, 'DM_GAMES_DIR': d}, capture_output=True, text=True)
            text = Path(d, 'game.h').read_text() if Path(d, 'game.h').exists() else ''
        return r, text

    def test_header_rows(self):
        r, text = self.run_game(self.ROWS, 'header', ID, '{d}/game.h')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('#define DM_GAME_MODULES {"main", "subsdk0", "subsdk1", "sdk"}', text)
        self.assertIn('#define DM_GAME_BUILD_MODULES {{"' + 'a' * 32 + '", "main subsdk0 sdk"}, {"' + 'd' * 32 + '", "main subsdk0 subsdk1 sdk"}}', text)

    def test_modules_of_a_rewritten_folder(self):
        r, _ = self.run_game(self.ROWS, 'modules', ID, '{d}/patched')
        self.assertEqual((r.returncode, r.stdout.strip()), (0, 'main subsdk0 subsdk1 sdk'), r.stderr)   # main's build is 1.8.0's
        r, _ = self.run_game(self.ROWS.replace('d' * 32, '2' * 32), 'modules', ID, '{d}/patched')
        self.assertEqual((r.returncode, r.stdout.strip()), (0, 'main subsdk0 subsdk1 sdk'), r.stderr)   # no row for its build: the profile's modules

    def test_modules_in_a_folder(self):
        sys.path.insert(0, str(REPO / 'dm/games'))
        import game
        with tempfile.TemporaryDirectory() as d:
            Path(d, ID).mkdir(); (Path(d, ID) / 'game.tsv').write_text(TSV.replace('modules\tmain\n', '') + self.ROWS)
            g = game.Game(Path(d, ID))
            for name in ('main', 'sdk', 'subsdk0'): Path(d, name).write_bytes(b'')
            self.assertEqual(g.modules_in(d), ['main', 'subsdk0', 'sdk'])
            self.assertEqual(g.build_modules()['a' * 32], ['main', 'subsdk0', 'sdk'])

    def test_unlisted_module_not_loaded(self):
        r, text = self.run_game(self.ROWS.replace('subsdk1=', 'subsdk2='), 'header', ID, '{d}/game.h')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('{"' + 'd' * 32 + '", "main subsdk0 sdk"}', text)
