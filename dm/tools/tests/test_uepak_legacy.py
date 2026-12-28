"""Small synthetic Unreal paks with the per-file index."""
import gzip
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'gfx/tools'))
import uepak


def string(text):
    data = text.encode() + b'\0'
    return struct.pack('<i', len(data)) + data


def archive(version, body, entries, *, guid=None, methods=b''):
    index = string('../../../') + struct.pack('<i', len(entries))
    for name, entry in entries:
        index += string(name) + entry
    if guid is None:
        guid = bytes(16) if version >= 7 else b''
    footer = guid + struct.pack('<BIIQQ', 0, 0x5a6f12e1, version, len(body), len(index)) + bytes(20)
    return body + index + footer + methods


def entry(offset, size, raw, *, table=b'', flags=0, method=1):
    fields = struct.pack('<qqqI', offset, size, raw, method if table else 0)
    return fields + bytes(20) + table + struct.pack('<BI', flags, 8 if table else 0)


class LegacyPak(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / 'base.pak'

    def test_blocks_and_stored_data(self):
        chunks = [b'abcdefgh', b'ijklm']
        a, b = map(zlib.compress, chunks)
        first = entry(0, 3, 3)
        prefix = first + b'raw'
        for version in (4, 5, 6, 7, 8):
            with self.subTest(version=version):
                # The repeated header is 53 bytes plus the count and two ranges.
                start = 89 + (len(prefix) if version == 4 else 0)
                middle = start + len(a)
                table = struct.pack('<i4q', 2, start, middle, middle, middle + len(b))
                second = entry(len(prefix), len(a + b), 13, table=table)
                methods = b'Zlib'.ljust(160, b'\0') if version == 8 else b''
                self.path.write_bytes(archive(version, prefix + second + a + b,
                                              [('A', first), ('B.uexp', second)], methods=methods))
                self.assertTrue(uepak.inline_shaders(str(self.path)))
                pak = uepak.Pak(str(self.path))
                with pak.f:
                    self.assertEqual(pak.version, version)
                    self.assertEqual(pak.read('A'), b'raw')
                    self.assertEqual(list(pak.read_blocks('B.uexp')), chunks)

    def test_gzip_block(self):
        raw = b'legacy gzip' * 32
        payload = gzip.compress(raw)
        table = struct.pack('<iqq', 1, 73, 73 + len(payload))
        record = entry(0, len(payload), len(raw), table=table, method=2)
        self.path.write_bytes(archive(6, record + payload, [('A', record)]))
        pak = uepak.Pak(str(self.path))
        with pak.f:
            self.assertEqual(pak.read('A'), raw)

    def test_shader_archive_discovery(self):
        name = 'Game/ShaderArchive-Global.ushaderbytecode'
        data = b'archive payload'
        record = entry(0, len(data), len(data))
        self.path.write_bytes(archive(7, record + data, [(name, record)]))
        self.assertEqual(uepak.unreal_paks(str(self.path.parent), inline=True), [])
        archives = list(uepak.shader_archives(str(self.path.parent), None))
        self.assertEqual(archives, [(Path(name).name, str(self.path), name, data, False)])

        streamed = uepak.shader_archives(str(self.path.parent), None, streamed=True)
        self.assertEqual([reader.read(0, len(data)) for _, _, _, reader, _ in streamed], [data])

    def test_patch_removes_only_the_named_file(self):
        with patch.dict(os.environ, DM_GAME='0400486024DEC000'):
            import shader_split
        update = self.path.with_name('patch_P.pak')
        a, b = entry(0, 1, 1), entry(54, 1, 1)
        self.path.write_bytes(archive(5, a + b'a' + b + b'b', [('A.uexp', a), ('B.uexp', b)]))
        for version in (6, 7):
            with self.subTest(version=version):
                update.write_bytes(archive(version, b'', [('A.uexp', entry(-1, 0, 0, flags=2))]))
                files = [(str(p), p.name) for p in (update, self.path)]
                jobs, taken = shader_split.ue_legacy_jobs(files)
                self.assertEqual(taken, {str(update), str(self.path)})
                self.assertEqual(jobs, [(str(self.path), self.path.name, (shader_split.UE_LEGACY, ('B.uexp',)))])

    def test_footer_bounds(self):
        for version in (5, 6, 7):
            with self.subTest(version=version):
                data = archive(version, b'', [])
                self.assertEqual(uepak.footer(io.BytesIO(data))[4], version)
                with self.assertRaises(ValueError):
                    uepak.footer(io.BytesIO(data[1:]))
                with self.assertRaises(ValueError):
                    uepak.footer(io.BytesIO(data + bytes(160)))
        with self.assertRaises(ValueError):
            uepak.footer(io.BytesIO(archive(7, b'', [], guid=b'')))

    def test_unsupported_layouts(self):
        with self.assertRaisesRegex(ValueError, 'pak version 9'):
            uepak.footer(io.BytesIO(archive(9, b'', [], methods=bytes(160))))
        for version in (5, 6, 7):
            with self.subTest(version=version):
                data = bytearray(archive(version, b'', []))
                data[-45] = 1
                with self.assertRaisesRegex(ValueError, 'encrypted'):
                    uepak.footer(io.BytesIO(data))
                record = entry(0, 1, 1, flags=1)
                self.path.write_bytes(archive(version, record + b'x', [('A', record)]))
                with self.assertRaisesRegex(ValueError, 'encrypted'):
                    uepak.Pak(str(self.path))

    def test_damaged_entries(self):
        for record in (entry(-1, 0, 0), entry(0, 3, 3), entry(0, 2, 1),
                       entry(0, 2, 1, table=struct.pack('<i', 0))):
            with self.subTest(record=record):
                self.path.write_bytes(archive(5, record + b'xx', [('B', record)]))
                with self.assertRaises(ValueError):
                    uepak.Pak(str(self.path))

    def test_damaged_ranges(self):
        for table in (struct.pack('<i', -1), struct.pack('<iqq', 1, 72, 74),
                      struct.pack('<iqq', 1, 73, 76), struct.pack('<iqq', 1, 75, 73),
                      struct.pack('<i4q', 2, 89, 90, 89, 91)):
            with self.subTest(table=table):
                bad = entry(0, 2, 1, table=table)
                self.path.write_bytes(archive(7, bad + b'xx', [('B', bad)]))
                with self.assertRaises(ValueError):
                    uepak.Pak(str(self.path))
