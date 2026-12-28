"""shader_split: Visual Concepts 2K's archives (vc2k, NBA 2K26): the 0A index names the archives and the entries over them; a full run scans each ZIP entry's
.shader members, each update uses its own offsets, and the archives 0A names go to no other reader. A synthetic 0A and 0C, no game files."""
import io
import os
import struct
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/gfx/tools'))
_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '010029B0118E8000'   # shader_split loads a profile at import; other tests expect no default game
import shader_split as ss
import vc2k
if _had is None: del os.environ['DM_GAME']
else: os.environ['DM_GAME'] = _had


def shader(stage_bits=1, code_size=0x100, ctl_size=0x880):
    code = bytearray(code_size); code[:4] = ss.GFX_MAGIC; struct.pack_into('<I', code, 0x30, stage_bits << 10)
    ctl = bytearray(ctl_size); ctl[:4] = ss.CTL_MAGIC; struct.pack_into('<I', ctl, 0x20, ctl_size); struct.pack_into('<I', ctl, 0x704, code_size)
    return bytes(ctl), bytes(code)


def record(ctl, code): return struct.pack('<IIII', vc2k.SH_MAGIC, 0, len(ctl), len(code)) + bytes(8) + ctl + code


def stored_zip(members):
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', zipfile.ZIP_STORED) as z:
        for name, data in members: z.writestr(name, data)
    d = b.getvalue()
    return d + bytes(-len(d) % 4)


def index(archives, entries):
    """0A: header (magic, version 4, archive count, -, entry count, -), 48-byte archive rows (size / 4, -, name), 16-byte entries (hash, offset / 4 << 29 | size)"""
    n_size = 0x30 + 48 * len(archives) + 16 * len(entries)
    rows = b''.join(struct.pack('<QQ32s', (n_size if nm == '0A' else size) // 4, 0, nm.encode()) for nm, size in archives)
    ents = b''.join(struct.pack('<QQ', i, (voff // 4) << 29 | sz) for i, (voff, sz) in enumerate(entries))
    hdr = vc2k.IDX_MAGIC + struct.pack('<5Q', 4, len(archives), 0, len(entries), 0)
    return hdr + rows + ents


class Vc2kArchives(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory(); d = Path(self.dir.name)
        self.ctl, self.code = shader()
        z = stored_zip([('ui/readme.txt', b'not a shader'), ('ui/blit.shader', record(self.ctl, self.code))])
        a_size = 0x30 + 48 * 2 + 16
        (d / '0A').write_bytes(index([('0A', 0), ('0C', len(z))], [(a_size, len(z))]))
        (d / '0C').write_bytes(z)
        self.files = [(str(d / '0A'), '0A'), (str(d / '0C'), '0C')]
        self.zip_len = len(z)

    def tearDown(self): self.dir.cleanup()

    def test_jobs_claim_the_archives(self):
        jobs, taken = vc2k.jobs(ss, self.files)
        self.assertEqual(taken, {p for p, _ in self.files}, '0A and every archive it names')
        self.assertEqual(jobs, [(self.files[1][0], '0C', ('VC2K', ((0, self.zip_len),)))])
        big, rest = ss.scan_jobs(self.files)
        self.assertIn(jobs[0], big)
        self.assertEqual(rest, [], 'no file 0A names is left to the other readers')

    def test_main_and_archive(self):
        (job,) = vc2k.jobs(ss, self.files)[0]
        result = ss.scan_file_in(job)
        self.assertEqual(len(result[1]), 1)
        z = Path(job[0]).read_bytes()
        embedded = vc2k.scan_main(ss, b'prefix' + z, 'main')
        self.assertEqual(embedded[0][1:], ('vs', self.ctl, self.code))

    def test_truncated_index(self):
        p = Path(self.files[0][0])
        p.write_bytes(p.read_bytes()[:-1])
        with self.assertRaises(SystemExit): vc2k.jobs(ss, self.files)

    def test_declared_size(self):
        import zlib
        with self.assertRaises(SystemExit):
            vc2k.record(ss, zlib.compress(bytes(512))[2:-4], 8, 8, 'test', [])

    def test_game_decoder_transport(self):
        # Supply a synthetic response through the host protocol. No proprietary stream or decoder is needed.
        from unittest.mock import patch
        raw = record(self.ctl, self.code)
        for method, codec in ((27, 5), (32, 11)):
            comp = bytes((0x8c, codec, 0x11, 0x22))
            request = io.BytesIO()
            response = io.BytesIO(struct.pack('<Q', len(raw)) + raw)
            found = []
            with patch.object(ss, '_OODLE', (request, response, None, None)):
                vc2k.record(ss, comp, method, len(raw), 'test', found)
            self.assertEqual(request.getvalue(), struct.pack('<QQ', len(comp), len(raw)) + comp)
            self.assertEqual(found, [('test', 'vs', self.ctl, self.code)])

    def test_update_uses_its_own_index(self):
        # The second build moves the ZIP containing a shared shader behind a different ZIP.
        d = Path(self.dir.name)
        first = (d / '0C').read_bytes()
        prefix = stored_zip([('readme', bytes(32))])
        second = prefix + first
        (d / '0C').write_bytes(second)
        start = 0x30 + 2 * 48 + 2 * 16
        (d / '0A').write_bytes(index([('0A', 0), ('0C', len(second))],
                                      [(start, len(prefix)), (start + len(prefix), len(first))]))
        jobs, rest = ss.scan_jobs(self.files, want={'0C'})
        self.assertEqual(rest, [])
        self.assertEqual(len(jobs), 1)
        self.assertEqual(jobs[0][2][1][-1], (len(prefix), len(first)))
        self.assertEqual(len(ss.scan_file_in(jobs[0])[1]), 1)

    def test_union_tables(self):
        profile = REPO / 'dm/games/0100CBF022E18000'
        mapping = (profile / 'shader_map.tsv').read_text().splitlines()
        keys = {row.split('\t')[3] for row in mapping if '.bin\t' in row}
        rows = (profile / 'shader_optional.tsv').read_text().splitlines()
        only = {v: {line.split('\t')[0] for line in rows if line.endswith(f'({v}) only')} for v in ('v196608', 'v655360')}
        self.assertTrue(all(only.values()))
        self.assertFalse(only['v196608'] & only['v655360'])
        self.assertLess(only['v196608'] | only['v655360'], keys)
        for version in only:
            available = keys - only[version]
            filtered = ss.absent_tables('shader_map.tsv', '\n'.join(mapping), only[version])
            self.assertEqual({row.split('\t')[3] for row in filtered.splitlines() if '.bin\t' in row}, available)
            pairs = ss.absent_tables('shader_pairs.tsv', (profile / 'shader_pairs.tsv').read_text(), only[version])
            for row in pairs.splitlines():
                if row and not row.startswith('#'):
                    self.assertLessEqual(set(row.split('\t')), available)
