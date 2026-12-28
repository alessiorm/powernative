"""Star Fox's data.zip reaches the split: a zip behind a VZIP preamble whose stored members are chains of 64 KB LZ4 chunks, each against the previous one, holding the engine's
shader binaries (a GLSLC-magic header, the code area, then the NVN2 control section). Synthetic bytes only."""
import contextlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

import lz4.block

from dm.tools.tests.test_split_gzip import REPO, ss

CHUNK = 0x10000


def nvn2_stage(sph_type, code_words=0x40):
    """(control section, code area) of one NVN2 stage: a 0x80-byte SPH (word 0 the stage) and instructions, no code header; the control's version 0xc9 at +4, its own length at +0x30, the code's at +0x44"""
    code = struct.pack('<I', sph_type) + bytes(0x7c) + bytes.fromhex('0f00000000000000') * code_words
    ctl = bytearray(0xe0); ctl[:4] = ss.CTL_MAGIC; struct.pack_into('<I', ctl, 4, 0xc9); struct.pack_into('<I', ctl, 0x30, len(ctl)); struct.pack_into('<I', ctl, 0x44, len(code))
    return bytes(ctl), code


def viper(ctl, code):   # the engine's shader binary: magic, code length, control length, 0, a 64-bit hash, code, control
    return b'\x91\x68\x86\x19' + struct.pack('<IIIQ', len(code), len(ctl), 0, 0x1234567887654321) + code + ctl


def chained(data):
    """The member as the engine stores it: [u32 length][LZ4 block] per 64 KB chunk, each block compressed against the previous chunk; a chunk that would not shrink is stored raw"""
    out, prev = bytearray(), b''
    for at in range(0, len(data), CHUNK):
        chunk = data[at:at + CHUNK]
        block = lz4.block.compress(chunk, store_size=False, dict=prev) if prev else lz4.block.compress(chunk, store_size=False)
        if len(block) >= len(chunk): block = chunk
        out += struct.pack('<I', len(block)) + block; prev = chunk
    return bytes(out)


def vzip(members, preamble=0x40):
    """A zip with a VZIP preamble: members = [(name, bytes on disk, file size, CRC of the data, method)]"""
    out = bytearray(b'VZIP' + bytes(preamble - 4)); central = bytearray()
    for name, disk, size, crc, method in members:
        nm = name.encode(); at = len(out)
        out += struct.pack('<4sHHHHHIIIHH', b'PK\x03\x04', 45, 0, method, 0, 0, crc, len(disk), size, len(nm), 0) + nm + disk
        central += struct.pack('<4sHHHHHHIIIHHHHHII', b'PK\x01\x02', 45, 45, 0, method, 0, 0, crc, len(disk), size, len(nm), 0, 0, 0, 0, 0, at) + nm
    cd = len(out); out += central
    out += struct.pack('<4sHHHHIIH', b'PK\x05\x06', 0, 0, len(members), len(members), len(central), cd, 0)
    return bytes(out)


def member(name, data, chain=True):
    disk = chained(data) if chain else data
    return (name, disk, len(data), zlib.crc32(data) & 0xffffffff, 0)


class ViperZip(unittest.TestCase):
    def scan(self, data, names, rel='data.zip'):
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()) as log:
            path = Path(t) / 'data.zip'; path.write_bytes(data)
            jobs, zips = ss.zip_jobs([(str(path), rel)])
            self.assertEqual(zips, {str(path)}); self.assertEqual(sorted(n for _, _, (_, ns) in jobs for n in ns), sorted(names))
            result = ss.scan_file((str(path), rel, (ss.ZIP, tuple(names))))
        return result, log.getvalue()

    def test_chained_members_hold_the_shaders(self):
        vs, ps = viper(*nvn2_stage(0x0461)), viper(*nvn2_stage(0x1462))
        big = viper(*nvn2_stage(0x0461, code_words=CHUNK // 4))   # over three chunks: the second and third decode against their predecessors
        self.assertGreater(len(big), 2 * CHUNK)
        data = vzip([member('8a2c93ccb633872a', vs), member('f34d11d5e85cc264', big), member('aa31b510cc6cebaa', ps, chain=False), member('d723ca0f3b93c5c0', b'{\n\t"segments": []\n}')])
        (rel, keys, pairs, extra), log = self.scan(data, ['8a2c93ccb633872a', 'f34d11d5e85cc264', 'aa31b510cc6cebaa', 'd723ca0f3b93c5c0'])
        self.assertEqual(log, ''); self.assertEqual(extra, {})
        self.assertEqual(sorted(v[1] for v in keys.values()), ['ps', 'vs', 'vs'])
        self.assertTrue(all('#VIPER' in v[0] for v in keys.values()))
        self.assertEqual({v[0].rsplit('/', 1)[1].split('#')[0] for v in keys.values()}, {'8a2c93ccb633872a', 'f34d11d5e85cc264', 'aa31b510cc6cebaa'})
        self.assertEqual(pairs, set())   # single-stage programs pair at draw time
        self.assertEqual(ss.group('/data.zip/8a2c93ccb633872a'), ss.group('/data.zip/x'))

    def test_a_damaged_chunk_is_a_red_line_not_an_exception(self):
        disk = bytearray(chained(viper(*nvn2_stage(0x0461)))); disk[8] ^= 0xff
        data = vzip([('8a2c93ccb633872a', bytes(disk), len(viper(*nvn2_stage(0x0461))), 0, 0)])
        (rel, keys, pairs, extra), log = self.scan(data, ['8a2c93ccb633872a'])
        self.assertEqual(keys, {}); self.assertEqual(extra[0], 'unreadable'); self.assertIn('8a2c93ccb633872a', log); self.assertIn('[RED]', log)

    def test_a_shader_binary_that_does_not_add_up_is_not_one(self):
        ctl, code = nvn2_stage(0x1462)
        self.assertIsNone(ss.viper_shader(viper(ctl, code) + b'\0', 'x'))   # a trailing byte: the lengths do not add up
        self.assertIsNone(ss.viper_shader(viper(ctl[:0x20], code), 'x'))   # too short a control section
        self.assertEqual([(s, len(c), len(k)) for _, s, c, k in ss.viper_shader(viper(ctl, code), 'x')], [('ps', len(ctl), len(code))])

    def test_cli_counts_the_members(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); rom = root / 'RomFS'; rom.mkdir(); main = root / 'main'; main.write_bytes(b'NSO0' + bytes(0xfc))
            (rom / 'data.zip').write_bytes(vzip([member('8a2c93ccb633872a', viper(*nvn2_stage(0x0461))), member('aa31b510cc6cebaa', viper(*nvn2_stage(0x1462)))]))
            dest = root / 'out'; dest.mkdir(); outputs = [dest / n for n in ('pkg', 'map.tsv', 'facts.tsv', 'pairs.tsv', 'pso.tsv')]
            proc = subprocess.run([sys.executable, REPO / 'dm/gfx/tools/shader_split.py', rom, main, *outputs], capture_output=True, text=True, env=dict(os.environ, DM_GAME='0400E88025B1A000', J='2'))
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr); self.assertNotIn('[RED]', proc.stdout + proc.stderr)
            self.assertIn('shaders: 2 (', proc.stdout)
            self.assertIn('/data.zip/8a2c93ccb633872a#VIPER', (dest / 'map.tsv').read_text())

    def test_targeted_split_skips_unmapped_zip_members_and_streams_chunks(self):
        # Issue #888: DM_SPLIT_TARGETED=1 reads only the members named by shader_map.tsv instead of decoding the entire archive,
        # and viper_zip_member streams each 64 KB chunk rather than buffering the whole compressed payload in RAM first.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); games = root / 'games'; game = games / '0400F00DF00D0001'; game.mkdir(parents=True)
            rom = root / 'RomFS'; rom.mkdir(); main = root / 'main'; build = bytes(range(0x20, 0x30))
            main.write_bytes(b'NSO0' + bytes(0x3c) + build + bytes(0x200))
            (game / 'game.tsv').write_text(f'title_id\t0400F00DF00D0001\nname\tSynth\nmodules\tmain\nbuild\tv0\t0\tmain={build.hex()}\nshader_note\tSynth shaders\nshader_groups\t/data.zip/=shader\n')
            s0 = viper(*nvn2_stage(0x0461, code_words=CHUNK // 4))
            bad_nonshader = ('huge_asset.bin', b'\xff\xff\xff\xff', 0x40000000, 0, 0)   # corrupt/huge unmapped member: must never be read when targeted
            zdata = vzip([member('8a2c93ccb633872a', s0), bad_nonshader])
            (rom / 'data.zip').write_bytes(zdata)

            # Assert chunked read never asks fp.read(info.compress_size) in a single call for a multi-chunk member
            import zipfile
            zp = rom / 'data.zip'
            with open(zp, 'rb') as raw_f:
                class SpyFp:
                    def __init__(self, f): self._f, self.reads = f, []
                    def seek(self, *a): return self._f.seek(*a)
                    def tell(self): return self._f.tell()
                    def read(self, n=-1):
                        self.reads.append(n); return self._f.read(n)
                with zipfile.ZipFile(raw_f) as z:
                    info = z.getinfo('8a2c93ccb633872a')
                    spy = SpyFp(z.fp); z.fp = spy
                    got = ss.viper_zip_member(z, info)
                    self.assertIsInstance(got, bytearray)
                    self.assertEqual(got, s0)
                    self.assertTrue(max(spy.reads) < info.compress_size, f'expected chunked reads below {info.compress_size}, got {spy.reads}')

            # Generate map.tsv via unfiltered job then run targeted CLI with corrupt unmapped member present
            res = ss.scan_file((str(zp), 'data.zip', (ss.ZIP, ('8a2c93ccb633872a',))))
            k0 = next(iter(res[1]))
            (game / 'shader_map.tsv').write_text(f'package\tindex\tstage\tdm_ctl_sha16\tsource\nvs_shader.bin\t0\tvertex\t{k0}\t/data.zip/8a2c93ccb633872a#VIPER\n')
            (game / 'shader_facts.tsv').write_text('')
            (game / 'shader_pairs.tsv').write_text('')
            (game / 'pso_pairs.tsv').write_text('')
            dest = root / 'out'; dest.mkdir(); outputs = [dest / n for n in ('pkg', 'map.tsv', 'facts.tsv', 'pairs.tsv', 'pso.tsv')]
            env = dict(os.environ, DM_GAME='0400F00DF00D0001', DM_GAMES_DIR=str(games), DM_SPLIT_TARGETED='1', J='1')
            proc = subprocess.run([sys.executable, REPO / 'dm/gfx/tools/shader_split.py', rom, main, *outputs], capture_output=True, text=True, env=env)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn('targeted zip: /data.zip: 1 of 2 members hold the shaders', proc.stdout)
            self.assertIn('targeted split: its tables are the profile', proc.stdout)


    def test_missing_mapped_zip_member_falls_back_to_full_archive_scan(self):
        # Review check for PR #946: when any mapped zip member is absent, zip_jobs warns and queues
        # every member so DM_SPLIT_TARGETED=1 falls back to scanning the full archive.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); games = root / 'games'; game = games / '0400F00DF00D0002'; game.mkdir(parents=True)
            rom = root / 'RomFS'; rom.mkdir(); main = root / 'main'; build = bytes(range(0x30, 0x40))
            main.write_bytes(b'NSO0' + bytes(0x3c) + build + bytes(0x200))
            (game / 'game.tsv').write_text(f'title_id\t0400F00DF00D0002\nname\tSynth\nmodules\tmain\nbuild\tv0\t0\tmain={build.hex()}\nshader_note\tSynth shaders\nshader_groups\t/data.zip/=shader\n')
            s0, s1 = viper(*nvn2_stage(0x0461)), viper(*nvn2_stage(0x1462))
            zp = rom / 'data.zip'
            zp.write_bytes(vzip([member('8a2c93ccb633872a', s0), member('aa31b510cc6cebaa', s1)]))

            with contextlib.redirect_stdout(io.StringIO()) as log:
                jobs, _ = ss.zip_jobs([(str(zp), 'data.zip')], names={'data.zip': {'8a2c93ccb633872a', 'deadbeef00000000'}})
            self.assertIn("[RED] /data.zip: 1 of the map's entries are not in the zip; every member is read", log.getvalue())
            self.assertEqual(sorted(n for _, _, (_, ns) in jobs for n in ns), ['8a2c93ccb633872a', 'aa31b510cc6cebaa'])

            res = ss.scan_file((str(zp), 'data.zip', (ss.ZIP, ('8a2c93ccb633872a',))))
            k0 = next(iter(res[1]))
            (game / 'shader_map.tsv').write_text(
                f'package\tindex\tstage\tdm_ctl_sha16\tsource\n'
                f'vs_shader.bin\t0\tvertex\t{k0}\t/data.zip/8a2c93ccb633872a#VIPER\n'
                f'ps_shader.bin\t0\tpixel\t0000000000000000\t/data.zip/deadbeef00000000#VIPER\n'
            )
            for name in ('shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv'):
                (game / name).write_text('')
            dest = root / 'out'; dest.mkdir(); outputs = [dest / n for n in ('pkg', 'map.tsv', 'facts.tsv', 'pairs.tsv', 'pso.tsv')]
            env = dict(os.environ, DM_GAME='0400F00DF00D0002', DM_GAMES_DIR=str(games), DM_SPLIT_TARGETED='1', J='1')
            proc = subprocess.run([sys.executable, REPO / 'dm/gfx/tools/shader_split.py', rom, main, *outputs], capture_output=True, text=True, env=env)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("[RED] /data.zip: 1 of the map's entries are not in the zip; every member is read", proc.stdout)
            self.assertIn("targeted split: not taken, the targeted scan made a shader_map.tsv that differs from the profile's", proc.stdout)
            out_map = (dest / 'map.tsv').read_text()
            self.assertIn('/data.zip/8a2c93ccb633872a#VIPER', out_map)
            self.assertIn('/data.zip/aa31b510cc6cebaa#VIPER', out_map)

    def test_scan_blob_accepts_bytearray_for_viper_and_pg_shaders(self):
        # viper_zip_member returns bytearray directly; verify downstream dict/set lookups work.
        vs_out = []
        ss.scan_blob(bytearray(viper(*nvn2_stage(0x0461))), '/data.zip/vs', vs_out)
        self.assertEqual(len(vs_out), 1)
        self.assertEqual(vs_out[0][1], 'vs')

        ctl = bytearray(0x880); ctl[:4] = ss.CTL_MAGIC; struct.pack_into('<I', ctl, 0x20, len(ctl))
        code = ss.GFX_MAGIC + bytes(0x2c) + struct.pack('<I', 0x0461) + bytes(0x7c) + bytes.fromhex('0f00000000000000') * 0x10
        struct.pack_into('<I', ctl, 0x704, len(code))
        pg = bytearray(b'VSO\0' + bytes(4) + struct.pack('<4I', len(ctl), 0x18, len(code), 0x18 + len(ctl)) + ctl + code)
        pg_out = []
        ss.scan_blob(pg, '/pg/test', pg_out)
        self.assertEqual(len(pg_out), 1)
        self.assertEqual(pg_out[0][1], 'vs')
        ent = ss.entry('/pg/test', 'vs', ctl, code, ss.skey(ctl, code))
        self.assertIsInstance(ent[2], bytes); self.assertIsInstance(ent[3], bytes)


if __name__ == '__main__': unittest.main()
