"""dm/tools/vk_prewarm.py: prewarm lists (dm/gfx/vk_android/vka_pwlist.h) merged into a profile's seed, each record once in first-seen order, lists of another key
layout refused; and dm/games/game.py seed, which compiles a profile's seed into the Android host's vk_prewarm_seed.h byte for byte."""
import gzip
import hashlib
import shutil
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools')); sys.path.insert(0, str(REPO / 'dm/games'))
import vk_prewarm  # noqa: E402

GSZ, LAYOUT = 1048, 0x1234abcd
C_SUM = 0x279b44e9   # vka_pw_sum of test_checksum's list


def rec(kind, keys, klen=0, fill=0):
    keys = (list(keys) + [0] * 5)[:5]
    body = bytes([fill]) * klen + b'\0' * (((klen + 7) & ~7) - klen)
    return vk_prewarm.REC.pack(kind, 0, 0, 0, klen, *keys) + body


def lst(recs, layout=LAYOUT, gsz=GSZ, magic=vk_prewarm.MAGIC2):
    if magic == vk_prewarm.MAGIC1:
        return vk_prewarm.HDR1.pack(magic, gsz, len(recs)) + b''.join(recs)
    return vk_prewarm.HDR2.pack(magic, gsz, len(recs), layout, 0) + b''.join(recs)


class Formats(unittest.TestCase):
    def test_c_sizes(self):
        """The record and header as vka_pwlist.h lays them out (pwrec 48 bytes, pwhdr2 24)"""
        self.assertEqual(vk_prewarm.REC.size, 48)
        self.assertEqual(vk_prewarm.HDR2.size, 24)
        h = (REPO / 'dm/gfx/vk_android/vka_pwlist.h').read_text()
        self.assertIn('typedef struct { uint8_t kind, bad, inst[2]; uint32_t klen; uint64_t key[5]; } pwrec;', h)
        self.assertIn('typedef struct { char magic[8]; uint32_t gkey_size, n, layout, sum; } pwhdr2;', h)
        kinds = dict((int(v), k) for k, v in re.findall(r'VKA_PW_(GFX|CS|MESH) = (\d)', h))
        self.assertEqual(kinds, {0: 'GFX', 1: 'CS', 2: 'MESH'})

    def test_merge_order_and_dedupe(self):
        a, b, c, m = rec(0, [1, 2], 152, 7), rec(1, [3]), rec(0, [4, 5], 152, 9), rec(2, [6, 7, 8], 152, 1)
        out = vk_prewarm.merge([('one', lst([a, b])), ('two', lst([b, c, a, m]))])
        gsz, layout, recs = vk_prewarm.parse(out)
        self.assertEqual((gsz, layout), (GSZ, LAYOUT))
        self.assertEqual([r for r, _ in recs], [a, b, c, m])
        self.assertEqual([k for _, k in recs], [0, 1, 0, 2])
        self.assertIn('4 keys (1 compute, 1 mesh, 2 vertex)', vk_prewarm.show('x', out))

    def test_bad_flag_not_identity(self):
        a = rec(0, [1, 2], 16, 3); bad = bytearray(a); bad[1] = 1
        _, _, recs = vk_prewarm.parse(lst([a]))
        self.assertEqual(len(recs), 1)
        _, _, recs = vk_prewarm.parse(lst([bytes(bad)]))
        self.assertEqual(recs, [], 'a record marked bad is left out')

    def test_record_count_includes_bad_records(self):
        # stop at the declared count and require every declared record header.
        bad = bytearray(rec(1, [1])); bad[1] = 1
        good = rec(1, [2])
        for magic in (vk_prewarm.MAGIC1, vk_prewarm.MAGIC2):
            self.assertEqual(vk_prewarm.parse(lst([bad], magic=magic) + good)[2], [])
            for missing in (1, len(good)):
                with self.subTest(magic=magic, missing=missing), self.assertRaisesRegex(vk_prewarm.Error, 'header for record 2 of 2'):
                    vk_prewarm.parse(lst([bad, good], magic=magic)[:-missing])

    def test_checksum(self):
        # XXH64's reference values, then a list and its checksum as vka_pw_sum (C) gives it
        self.assertEqual(vk_prewarm.xxh64(b''), 0xEF46DB3751D8E999)
        self.assertEqual(vk_prewarm.xxh64(b'abc'), 0x44BC2CF5AD770999)
        self.assertEqual(vk_prewarm.xxh64(b'Nobody inspects the spammish repetition'), 0xFBCEA83C8A378BF1)
        plain = lst([rec(0, [1, 2], 152, 7), rec(1, [3]), rec(2, [6, 7, 8], 13, 1)])
        self.assertEqual(vk_prewarm.checksum(plain), C_SUM)
        good = plain[:20] + struct.pack('<I', vk_prewarm.checksum(plain)) + plain[24:]
        self.assertEqual(vk_prewarm.parse(good), vk_prewarm.parse(plain), 'the same records with and without a checksum')
        for at in (12, 16, 24 + 8, len(good) - 9):   # record count, layout, a key, a state byte
            bad = bytearray(good); bad[at] ^= 1
            with self.subTest(at=at), self.assertRaisesRegex(vk_prewarm.Error, 'two: damaged'):
                vk_prewarm.merge([('one', plain), ('two', bytes(bad))])
        with self.assertRaisesRegex(vk_prewarm.Error, 'damaged'):
            vk_prewarm.parse(good + bytes(8))

    def test_refusals(self):
        a = rec(0, [1], 16)
        with self.assertRaisesRegex(vk_prewarm.Error, 'key layout'):
            vk_prewarm.merge([('one', lst([a])), ('two', lst([a], layout=LAYOUT + 1))])
        with self.assertRaisesRegex(vk_prewarm.Error, 'NXVKPW1'):
            vk_prewarm.merge([('old', lst([a], magic=vk_prewarm.MAGIC1))])
        with self.assertRaisesRegex(vk_prewarm.Error, 'not a prewarm list'):
            vk_prewarm.parse(b'garbage garbage garbage garbage')
        with self.assertRaisesRegex(vk_prewarm.Error, 'runs past'):
            vk_prewarm.parse(lst([a])[:-8])

    def test_cli_merge(self):
        with tempfile.TemporaryDirectory() as d:
            p1, p2, out = Path(d, 'a.keys'), Path(d, 'b.keys'), Path(d, 'out.keys')
            p1.write_bytes(lst([rec(1, [5])])); p2.write_bytes(lst([rec(1, [5]), rec(1, [6])]))
            r = subprocess.run([sys.executable, str(REPO / 'dm/tools/vk_prewarm.py'), 'merge', '-o', str(out), str(p1), str(p2)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(len(vk_prewarm.parse(out.read_bytes())[2]), 2)
            p2.write_bytes(lst([rec(1, [6])], layout=1))
            r = subprocess.run([sys.executable, str(REPO / 'dm/tools/vk_prewarm.py'), 'merge', '-o', str(out), str(p1), str(p2)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)


class MetalImport(unittest.TestCase):
    def test_graphics_priority(self):
        import game
        from types import SimpleNamespace
        vs, fs = '1234567890abcdef', 'fedcba0987654321'
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            profile = SimpleNamespace(table=lambda name: root / name)
            log = root / 'run.log'
            line = (f'[vk] pipeline made on the frame path (25.5 ms, linked), not in the prewarm list: '
                    f'no record with these shaders (vs {vs} fs {fs}; first met in this run)\n')
            log.write_text(line + line.replace('25.5', '12.3') +
                           line.replace('25.5', '500.0').replace('on the frame path', 'in the background'))
            self.assertEqual(vk_prewarm.graphics_costs([log]), {(vs, fs): 25.5})
            profile.table('vk_prewarm_graphics.tsv').write_text(f'{fs}\t{vs}\t1\t0\t8\n{vs}\t{fs}\t1\t0\t1\n')
            before = game.graphics_seed(profile)
            profile.table('vk_graphics_costs.tsv').write_text(f'{vs}\t{fs}\t25.5\n')
            self.assertEqual(game.graphics_seed(profile)[1:3], before[2:0:-1])

    def test_graphics_import_and_packing(self):
        import game
        from types import SimpleNamespace
        vs, fs = '1234567890abcdef', 'fedcba0987654321'

        def render(v, f, size=512, samples=4, merged=0):
            rec = bytearray(size)
            struct.pack_into('<24s24sBBBB', rec, 0, (v + '_b').encode(), (f + '_b').encode(), 0, 1, merged, 0)
            struct.pack_into('<I8xI', rec, 144, samples, 1)
            return 'R\t' + rec.hex() + '\n'

        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            profile = SimpleNamespace(table=lambda name: root / name)
            source = root / 'pso_manifest.tsv.gz'
            source.write_bytes(gzip.compress((render(vs, fs, samples=1) + render(vs, fs, merged=1) +
                                              render(vs, fs, samples=3) + render(fs, vs) +
                                              ''.join(render(vs, fs, n) for n in (432, 440, 504, 512))).encode()))
            # Profiles with only an on-device shader map retain candidates for runtime validation.
            self.assertEqual(len(list(vk_prewarm.graphics_candidates(source, profile))), 3)
            profile.table('shader_map.tsv').write_text(f'a\t0\tvertex\t{vs}\na\t1\tpixel\t{fs}\n')
            rows = list(vk_prewarm.graphics_candidates(source, profile))
            self.assertEqual(rows, [(vs, fs, 4, 1, 4), (vs, fs, 1, 1, 1)])
            path = profile.table('vk_prewarm_graphics.tsv')
            path.write_text(''.join('\t'.join(map(str, row)) + '\n' for row in rows))
            header = game.graphics_seed(profile)
            self.assertEqual(bytes.fromhex(header[1].strip('"').replace('\\x', '')),
                             struct.pack('<QQB', int(vs, 16), int(fs, 16), 0x14))
            path.write_text(f'{vs}\t{fs}\t3\t0\t1\n')
            with self.assertRaises(ValueError):
                game.graphics_seed(profile)
            source.write_bytes(gzip.compress(b'R\t0102\n'))
            with self.assertRaises(vk_prewarm.Error):
                list(vk_prewarm.graphics_candidates(source, profile))

    def test_compute_order_stage_filter_and_gzip(self):
        first, second, vertex = 'aabbccddeeff0001', '1234567890abcdef', '1234567890abcdee'
        rows = (f'R\t{vertex}\nC\t{first.upper()}_b\nC\t{second}\nC\t{first}\n'
                f'C\t{vertex}_b\nC\t{second}_other\nM\t-\tignored\n')
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)
            shader_map = p / 'shader_map.tsv'
            shader_map.write_text(f'a.bin\t0\tcompute\t{first}\tsource\n'
                                  f'a.bin\t1\tcompute\t{second}\tsource\n'
                                  f'a.bin\t2\tvertex\t{vertex}\tsource\n')
            plain, compressed = p / 'pso_manifest.tsv', p / 'pso_manifest.tsv.gz'
            plain.write_text(rows)
            compressed.write_bytes(gzip.compress(rows.encode()))
            for manifest in (plain, compressed):
                self.assertEqual(vk_prewarm.import_compute(manifest, shader_map), ([first, second], 1))


class BuildRecipes(unittest.TestCase):
    def test_build_and_stage_checks(self):
        import game
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build = 'build\tv1\tmain=' + 'a' * 32
            (root / 'game.tsv').write_text(build.replace('v1', 'v1\t1.0') + '\n')
            (root / 'shader_map.tsv').write_text('shader\t0\tcompute\t1122334455667788\tsource\n')
            path = root / 'vk_prewarm.tsv'
            profile = game.Game(root)
            record = 'compute\t1122334455667788\n'
            for prefix in ('', 'recipe\t2\n'):
                path.write_text(prefix + build + '\n' + record)
                with self.assertRaisesRegex(ValueError, 'recipe version'):
                    vk_prewarm.recipe_list(profile, path)
            build = 'recipe\t1\n' + build
            path.write_text(build + '\n' + record * 2)
            modules, data = vk_prewarm.recipe_list(profile, path)
            self.assertEqual(modules, {'main': 'a' * 32})
            self.assertEqual(len(vk_prewarm.parse(data)[2]), 1)
            path.write_text(build[:-1] + 'b\n' + record)
            with self.assertRaisesRegex(ValueError, 'registered modules'):
                vk_prewarm.recipe_list(profile, path)
            path.write_text(build + '\nstate\t1\tsamples=1\ndraw\t1\t1122334455667788\t1122334455667788\n')
            with self.assertRaisesRegex(ValueError, 'stage mismatch'):
                vk_prewarm.recipe_list(profile, path)

    def test_multiple_attachments(self):
        state = vk_prewarm.recipe_state(['ncolor=8', 'cfmt7=122', 'att7.mask=15', 'fs_variant=4'])
        self.assertEqual((state[28], state[40], state[49], state[207]), (122, 8, 4, 15))
        for field in ('ncolor=9', 'fs_variant=5'):
            with self.assertRaises(ValueError):
                vk_prewarm.recipe_state([field])

    def test_draw_capture_preserves_states(self):
        import game
        vs, fs = '1234567890abcdef', 'deadbeef12345678'
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'game.tsv').write_text('build\tv1\t1.0\tmain=' + 'a' * 32 + '\n')
            (root / 'shader_map.tsv').write_text(f'x\t0\tvertex\t{vs}\tx\ny\t0\tpixel\t{fs}\ty\n')
            profile = game.Game(root)
            path = root / 'vk_prewarm.tsv'

            def draw(mask, inst=0):
                k = vk_prewarm.recipe_state(['samples=1', f'vin_u={mask}', 'att0.mask=15'])
                return vk_prewarm.REC.pack(0, 0, inst, 0, len(k), int(vs, 16), int(fs, 16), 0, 0, 0) + k + bytes(-len(k) % 8)

            a, b = draw(0), draw(16)
            # Ignore a draw with instancing or a key byte the recipe format cannot encode.
            unknown = bytearray(b)
            unknown[vk_prewarm.REC.size + 50] = 4
            data = lst([a, b, a, draw(16, 1), unknown], layout=0x3710792d, gsz=992)
            costs = {(vs, fs): 16}
            text, raw = vk_prewarm.captured_draws(profile, 'v1', data, costs, 16)
            self.assertEqual(raw, a + b)
            path.write_text(text)
            self.assertEqual(vk_prewarm.recipe_list(profile, path)[1][vk_prewarm.HDR2.size:], raw)
            with self.assertRaisesRegex(vk_prewarm.Error, 'no representable'):
                vk_prewarm.captured_draws(profile, 'v1', data, costs, 17)
            with self.assertRaisesRegex(vk_prewarm.Error, 'layout'):
                vk_prewarm.captured_draws(profile, 'v1', lst([a]), costs, 16)

    def test_draw_import_checks_build_and_protects_inputs(self):
        import game
        profile = game.load('0400C3F00006E000')
        version = 'v983040'
        main = profile.builds()[version]['main']
        source = REPO / 'dm/games' / profile.id / 'vk_prewarm.tsv'
        _, data = vk_prewarm.recipe_list(profile, source)
        first = vk_prewarm.parse(data)[2][0][0]
        vs, fs = vk_prewarm.REC.unpack_from(first)[5:7]
        with tempfile.TemporaryDirectory() as folder:
            keys, log, out = (Path(folder) / name for name in ('capture.keys', 'run.log', 'out.tsv'))
            keys.write_bytes(data)
            line = (f'profile {profile.id}\npipeline made on the frame path (16.0 ms, linked), '
                    f'not in the prewarm list: no record with these shaders (vs {vs:016x} fs {fs:016x};\n')
            log.write_text(line)

            def run(dest, threshold='16', *extra):
                return subprocess.run([sys.executable, vk_prewarm.__file__, 'import-draws', profile.id,
                                       version, keys, log, '--min-ms', threshold, '-o', dest, *extra],
                                      capture_output=True, text=True)

            self.assertIn('main build', run(out).stderr)
            self.assertFalse(out.exists())
            log.write_text(line + main)
            self.assertIn('separate output', run(keys).stderr)
            self.assertEqual(keys.read_bytes(), data)
            self.assertIn('finite', run(out, 'nan').stderr)
            result = run(out)
            self.assertEqual(result.returncode, 0, result.stderr)
            _, imported = vk_prewarm.recipe_list(profile, out)
            self.assertEqual(vk_prewarm.parse(imported)[2][0][0], first)

            other = Path(folder) / 'other.log'
            other.write_text(line)
            self.assertIn('main build', run(out, '16', '--capture', keys, other).stderr)
            other.write_text(line + main)
            self.assertIn('separate output', run(other, '16', '--capture', keys, other).stderr)
            self.assertEqual(run(out, '16', '--capture', keys, other).returncode, 0)
            self.assertEqual(vk_prewarm.recipe_list(profile, out)[1], imported)
            # A matching timing in a run without this draw must never qualify it.
            empty = vk_prewarm.HDR2.pack(vk_prewarm.MAGIC2, 992, 0, 0x3710792d, 0)
            with self.assertRaisesRegex(vk_prewarm.Error, 'no representable'):
                vk_prewarm.capture_group(profile, version, [(data, {}), (empty, vk_prewarm.graphics_costs([log]))], 16)

    @unittest.skipUnless(shutil.which('clang'), 'needs clang')
    def test_recipe_contract(self):
        def compile_checks(checks):
            return subprocess.run(['clang', '-I', REPO / 'dm/gfx/vk_android', '-x', 'c', '-fsyntax-only', '-'],
                                  input='#include "vka_pwlist.h"\n' + checks, text=True, capture_output=True)
        checks = vk_prewarm.recipe_checks()
        valid = compile_checks(checks)
        self.assertEqual(valid.returncode, 0, valid.stderr)
        for incompatible in (checks.replace('VKA_RECIPE_VERSION == 1', 'VKA_RECIPE_VERSION == 2'),
                             checks.replace('att[7].mask) == 207', 'att[7].mask) == 206')):
            self.assertNotEqual(compile_checks(incompatible).returncode, 0)

    def test_compiled_recipes(self):
        import game
        # Digests cover the ordered, accepted capture records before factoring out repeated state.
        expected = {
            '010015100B514000': (243, 'd453430ab13c2d1b05ae157ca4b594f5439f57d998d48cacc9d11884ce7f3b87'),
            '0100152000022000': (64, '1d3c1c49f3c452313f498eb02c4da66f6dff95ecf8eb769bfa615387aeb76f31'),
            '01004D300C5AE000': (4, '7836c7b4e9163acef86c9b5543f896cfc17db278804387c0e65ad764ab1bcae5'),
            '01007EF00011E000': (24, '1fe98523951f591f3e80627a26dc908f7dfe095d3ff800420c0c07e18323b8b4'),
            '0400245021D2C000': (6, '48f2398869c676ed1022bd3da1e89dc6061651397cf6974721626e2b11d9860b'),
            '04003F40232DE000': (4, 'a76bbdef67598b2e610a96ffe72e345f1f04f0e65c65fdc5888ecc6abe764407'),
            '040041E0212AE000': (4, '5e96f2380428570b231e47895c1d8b181c73dc048528ddd493b0ad259de90488'),
            '0400486024DEC000': (2060, '07636c0c7e8370b66342569cd68cb8c25b927aac0e127eab707c6bbaa4c04aac'),
            '040074A01BF12000': (833, 'c53174dd1af83cb32599149b0ce79a620acf68c58f4210ceb9f0737d70cc4e77'),
            '040077201BE50000': (3805, '719ec323d9fee31fbe42c8b55d07d53bf8920c2a142cb8b8edb04afc3855bf57'),
            '04007EF01F8AE000': (4, '5cb60109f4d771583a37f516631305d1555c1214f1ac029f068e60c10331631a'),
            '04008E001F098000': (39, '8fbc6ad2778156af5739ce4fddf4f3d832330f0a632572cb2bde4bb927b67da7'),
            '0400A3A01EE4C000': (16, '1cbdc78122bd5376258f066b3b76b998903456c7028392e3a90fccee1d8a8fd4'),
            '0400C3F00006E000': (2019, '686b82de239770dcb4b99d81ddcdf7252a8bfa476901d8856ba1e57d669da840'),
            '0400E88025B1A000': (29, 'b98c8996d0f1d11b4cbf60ee16f828341c3c9ce9deb09b5abde1721f691100d8'),
            '0400F2C0115B6001': (7, '1b1d2336211380c03ca85c6d681f9c16dd281fd15d6ea575092db346806b6a77'),
        }
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for title, (count, digest) in expected.items():
                profile = game.load(title)
                text = game.seed_header(profile)
                body = text.split('dm_vk_recipes[]', 1)[1].split('= {', 1)[1].split('};', 1)[0]
                data = bytes(map(int, re.findall(r'\d+', body)))
                _, original_data = vk_prewarm.recipe_list(profile, profile.table('vk_prewarm.tsv'))
                self.assertEqual(hashlib.sha256(original_data[vk_prewarm.HDR2.size:]).hexdigest(), digest)
                self.assertCountEqual(vk_prewarm.parse(original_data)[2], vk_prewarm.parse(data)[2])
                self.assertEqual(len(vk_prewarm.parse(data)[2]), count)
                original = profile.dir / game.SEED
                if original.exists():
                    old = original.read_bytes()
                    merged = vk_prewarm.merge([('original', old), ('recipes', data)])
                    self.assertEqual(len(vk_prewarm.parse(merged)[2]), count + len(vk_prewarm.parse(old)[2]))
                (root / title).mkdir()
                (root / title / game.SEED).write_bytes(data)
            if shutil.which('clang'):
                checker = root / 'check'
                subprocess.run(['clang', '-O1', f'-DGAMES_DIR="{root}"', str(REPO / 'dm/host/tests/t_android_pwlist.c'),
                                '-o', str(checker)], check=True)
                subprocess.run([str(checker)], check=True)


class SeedHeader(unittest.TestCase):
    def test_header_bytes(self):
        """game.py seed: the profile's vk_prewarm.bin byte for byte, or an empty seed for a profile without one"""
        import game
        for g in game.all_games():
            text = game.seed_header(g)
            n = int(re.search(r'dm_vk_prewarm_seed_len = (\d+);', text).group(1))
            body = text.split('= {', 1)[1].split('};', 1)[0]
            vals = [int(x) for x in re.findall(r'\d+', body)]
            p = g.dir / game.SEED
            if p.is_file():
                self.assertEqual(bytes(vals[:n]), p.read_bytes(), g.id)
                vk_prewarm.parse(p.read_bytes(), str(p))   # readable (the C test t_android_pwlist checks its key layout against the host's)
            else:
                self.assertEqual(n, 0, g.id)
            compute = g.dir / game.COMPUTE_SEED
            lines = compute.read_text().splitlines() if compute.is_file() else []
            keys = [line for line in lines if line and not line.startswith('#')]
            starter = g.table('shader_first.tsv')
            order = starter.read_text().splitlines() if starter.exists() else []
            first = [row.split()[0] for row in order if row.endswith('\tcs') and row.split()[0] in keys]
            expected = list(dict.fromkeys(first + keys))
            self.assertEqual(len(expected), len(keys), g.id)
            self.assertEqual(re.findall(r'UINT64_C\(0x([0-9a-f]{16})\)', text), expected, g.id)
            self.assertIn(f'dm_vk_compute_first = {len(first)};', text)
            if keys:
                matches = vk_prewarm.recipe_keys(g.table('shader_map.tsv'))
                self.assertTrue(all(matches.get(k) == 'compute' for k in keys), g.id)
                builds = [m for line in lines if line.startswith('# main ') for m in line.split()[2:]]
                self.assertTrue(builds, g.id)
                for build in builds:
                    self.assertIn(f'"{build}"', text)


if __name__ == '__main__':
    unittest.main()
